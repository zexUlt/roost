// The one check that a path of a plugin manifest stays inside the plugin
// directory: roostd, the window's loader and the native library loader use it.

#include <QTest>

#include <optional>

#include "core/plugin_path.hpp"

using namespace roost;

class PluginPathTest : public QObject {
    Q_OBJECT

private slots:
    void InsideIsResolved_data() {
        QTest::addColumn<QString>("directory");
        QTest::addColumn<QString>("path");
        QTest::addColumn<QString>("resolved");
        QTest::newRow("plain") << "/p/a" << "x.qml" << "/p/a/x.qml";
        QTest::newRow("nested") << "/p/a" << "qml/x.qml" << "/p/a/qml/x.qml";
        QTest::newRow("dot dot inside")
            << "/p/a" << "qml/../x.qml" << "/p/a/x.qml";
        QTest::newRow("trailing slash on the directory")
            << "/p/a/" << "x.qml" << "/p/a/x.qml";
        QTest::newRow("dot dot in the directory")
            << "/p/b/../a" << "x.qml" << "/p/a/x.qml";
        QTest::newRow("dot in the directory")
            << "/p/./a//" << "x.qml" << "/p/a/x.qml";
        QTest::newRow("root directory") << "/" << "x.qml" << "/x.qml";
    }
    void InsideIsResolved() {
        QFETCH(QString, directory);
        QFETCH(QString, path);
        QFETCH(QString, resolved);
        QCOMPARE(PathInsidePlugin(directory, path), resolved);
    }

    void OutsideIsRefused_data() {
        QTest::addColumn<QString>("directory");
        QTest::addColumn<QString>("path");
        QTest::newRow("dot dot") << "/p/a" << "../x.qml";
        QTest::newRow("dot dot deep") << "/p/a" << "qml/../../x.qml";
        QTest::newRow("absolute") << "/p/a" << "/p/a/x.qml";
        QTest::newRow("empty path") << "/p/a" << "";
        QTest::newRow("dot") << "/p/a" << ".";
        QTest::newRow("the directory itself") << "/p/a" << "qml/..";
        QTest::newRow("common prefix") << "/p/a" << "../a2/x.qml";
        QTest::newRow("common prefix, trailing slash")
            << "/p/plugin/" << "../plugin2/x";
        QTest::newRow("empty directory") << "" << "x.qml";
        QTest::newRow("relative directory") << "p/a" << "x.qml";
    }
    void OutsideIsRefused() {
        QFETCH(QString, directory);
        QFETCH(QString, path);
        QVERIFY(!PathInsidePlugin(directory, path));
    }
};

QTEST_GUILESS_MAIN(PluginPathTest)
#include "plugin_path_test.moc"
