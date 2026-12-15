// The icon of the window: PNGs of 16 to 512 pixels are compiled in, every one
// a real picture of its size, and InstallWindowIcon puts them on the
// application on Linux, which is what gives an X11 window its _NET_WM_ICON; on
// macOS it leaves the application icon to the bundle.

#include <QGuiApplication>
#include <QIcon>
#include <QImage>
#include <QSize>
#include <QTest>

#include "roost/window_icon.hpp"

using namespace roost;

class WindowIconTest : public QObject {
    Q_OBJECT

private slots:
    void HasEverySizeOfThePackage() {
        const QIcon icon = WindowIcon();
        QVERIFY(!icon.isNull());
        const QList<QSize> sizes = icon.availableSizes();
        for (const int size : {16, 32, 48, 64, 128, 256, 512}) {
            QVERIFY2(sizes.contains(QSize(size, size)),
                     qPrintable(QString::number(size)));
        }
    }

    void EveryPixmapHasItsOwnSizeAndPixels_data() {
        QTest::addColumn<int>("size");
        for (const int size : {16, 32, 48, 64, 128, 256, 512}) {
            QTest::newRow(qPrintable(QString::number(size))) << size;
        }
    }
    void EveryPixmapHasItsOwnSizeAndPixels() {
        QFETCH(int, size);
        const QImage image = WindowIcon().pixmap(QSize(size, size)).toImage();
        QCOMPARE(image.size(), QSize(size, size));
        // A picture, not an empty file: more than one colour anywhere.
        bool other = false;
        for (int y = 0; y < size && !other; ++y) {
            for (int x = 0; x < size && !other; ++x) {
                other = image.pixel(x, y) != image.pixel(0, 0);
            }
        }
        QVERIFY(other);
    }

#ifdef Q_OS_MACOS
    // The Dock icon of the running app is the one of the bundle, not the
    // window icon of Qt (the Linux PNGs).
    void InstallLeavesTheApplicationIconToTheBundle() {
        InstallWindowIcon();
        QVERIFY(QGuiApplication::windowIcon().isNull());
    }
#else
    void InstallSetsTheWindowIconOfTheApplication() {
        InstallWindowIcon();
        const QList<QSize> sizes =
            QGuiApplication::windowIcon().availableSizes();
        for (const int size : {16, 32, 48, 64, 128, 256}) {
            QVERIFY2(sizes.contains(QSize(size, size)),
                     qPrintable(QString::number(size)));
        }
    }
#endif
};

QTEST_MAIN(WindowIconTest)
#include "window_icon_test.moc"
