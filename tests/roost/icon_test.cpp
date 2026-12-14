// The shared Icon (src/qml_api/Icon.qml, Roost.Api) at a device pixel ratio of
// 2 (QT_SCALE_FACTOR, set before the application exists, so this file has its
// own main), offscreen and without roostd: the raster has a pixel for every
// device pixel at every size, the colour is in the SVG and is drawn.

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

}  // namespace

class IconTest : public QObject {
    Q_OBJECT

private slots:
    void TheRasterHasAPixelForEveryDevicePixel() {
        // Declared first, so it is deleted after the item.
        QQuickWindow window;
        QQmlEngine engine;
        QQmlComponent component(&engine);
        component.setData(R"(
            import QtQuick
            import Roost.Api
            Item {
                width: 80
                height: 40
                Icon {
                    objectName: "icon16"
                    x: 0
                    paths: '<path d="M4 4h16v16h-16z"/>'
                    color: "#ff0000"
                }
                Icon {
                    objectName: "icon14"
                    x: 30
                    size: 14
                    paths: '<path d="M4 4h16v16h-16z"/>'
                }
            }
        )",
                          QUrl());
        std::unique_ptr<QObject> created(component.create());
        QVERIFY2(created != nullptr, qPrintable(component.errorString()));
        auto* const root = qobject_cast<QQuickItem*>(created.get());
        window.resize(80, 40);
        root->setParentItem(window.contentItem());
        window.show();
        QVERIFY(QTest::qWaitForWindowExposed(&window));
        QCOMPARE(window.effectiveDevicePixelRatio(), 2.0);

        auto* const big = root->findChild<QQuickItem*>("icon16");
        auto* const small = root->findChild<QQuickItem*>("icon14");
        QVERIFY(big != nullptr && small != nullptr);
        QCOMPARE(big->width(), 16.0);
        QCOMPARE(small->width(), 14.0);
        QTRY_COMPARE_WITH_TIMEOUT(big->property("status").toInt(), IMAGE_READY,
                                  TIMEOUT_MS);
        QTRY_COMPARE_WITH_TIMEOUT(small->property("status").toInt(),
                                  IMAGE_READY, TIMEOUT_MS);

        QCOMPARE(big->property("sourceSize").toSize(), QSize(32, 32));
        QCOMPARE(small->property("sourceSize").toSize(), QSize(28, 28));

        // The colour is in the SVG and on the screen: a red stroke is drawn.
        QVERIFY(big->property("svg").toString().contains("rgb(255,0,0)"));
        const QImage shot = window.grabWindow();
        QVERIFY(!shot.isNull());
        bool red = false;
        for (int y = 0; y < 32 && !red; ++y) {
            for (int x = 0; x < 32 && !red; ++x) {
                red = shot.pixelColor(x, y) == QColor(255, 0, 0);
            }
        }
        QVERIFY(red);
    }
};

int main(int argc, char** argv) {
    qputenv("QT_SCALE_FACTOR", "2");
    if (qEnvironmentVariableIsEmpty("QT_QPA_PLATFORM")) {
        qputenv("QT_QPA_PLATFORM", "offscreen");
    }
    QGuiApplication app(argc, argv);
    roost::SelectControlsStyle();
    IconTest test;
    return QTest::qExec(&test, argc, argv);
}

#include "icon_test.moc"
