// The built plugin logs as the window gets it: its manifest through the real
// LoadManifest (a plugin with `window.preload`, no backend, no native library)
// and the QML module RoostLogs loaded from the plugin directory by an engine,
// over a real log file in a temporary directory.

#include <QFile>
#include <QQmlComponent>
#include <QQmlEngine>
#include <QTemporaryDir>
#include <QTest>

#include <memory>

#include "roostd/manifest.hpp"

using namespace roost;

namespace {

constexpr int TIMEOUT_MS = 15000;

// 30 lines of the log format, the level D, I, W, C, F in turn. The module is
// loaded from the plugin directory, so this test does not link the library of
// the model: a second copy of its classes would be a second set of meta
// objects.
QByteArray ThirtyLines() {
    QByteArray lines;
    for (int n = 0; n < 30; ++n) {
        lines +=
            QStringLiteral("2025-10-09T12:00:%1.000 pid=1 %2 test: line %3\n")
                .arg(n, 2, 10, QLatin1Char('0'))
                .arg(QLatin1Char("DIWCF"[n % 5]))
                .arg(n)
                .toUtf8();
    }
    return lines;
}

}  // namespace

class LogsModuleTest : public QObject {
    Q_OBJECT

private slots:
    void TheManifestIsAPreloadedPluginWithoutABackend() {
        const auto manifest = LoadManifest(QStringLiteral(LOGS_PLUGIN_DIR));
        QVERIFY2(manifest.has_value(),
                 manifest ? "" : qPrintable(manifest.error()));
        QCOMPARE(manifest->Id, QStringLiteral("logs"));
        QVERIFY(manifest->Preload);
        QVERIFY(manifest->Backend.isEmpty());
        QVERIFY(manifest->Native.has_value());
        QCOMPARE(manifest->Native->QmlImportPath, QStringLiteral("qml"));
        QVERIFY(manifest->Native->Library.isEmpty());
        // The panel, the item of the status bar, the command and its key.
        QVERIFY(manifest->Contributes.contains("bottomPanels"));
        QVERIFY(manifest->Contributes.contains("statusItems"));
        QVERIFY(manifest->Contributes.contains("commands"));
        QVERIFY(manifest->Contributes.contains("keybindings"));
    }

    void TheModuleLoadsFromThePluginDirectoryAndReadsAFile() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        QFile file(dir.filePath("roost.log"));
        QVERIFY(file.open(QIODevice::WriteOnly));
        QVERIFY(file.write(ThirtyLines()) > 0);
        file.close();

        QQmlEngine engine;
        engine.addImportPath(QStringLiteral(LOGS_QML_IMPORT_PATH));
        QQmlComponent component(&engine);
        component.setData(R"(
import QtQml
import RoostLogs

LogModel {
}
)",
                          QUrl());
        std::unique_ptr<QObject> object(component.create());
        QVERIFY2(object != nullptr, qPrintable(component.errorString()));
        auto* model = qobject_cast<QAbstractListModel*>(object.get());
        QVERIFY(model != nullptr);
        QCOMPARE(object->property("started").toBool(), false);
        QCOMPARE(model->rowCount(), 0);

        QVERIFY(object->setProperty("directory", dir.path()));
        QVERIFY(object->setProperty("minLevel", "W"));
        QVERIFY(object->setProperty("shown", true));
        QTRY_VERIFY_WITH_TIMEOUT(object->property("loaded").toBool(),
                                 TIMEOUT_MS);
        // Of 30 lines D, I, W, C, F in turn: 18 are W or more.
        QCOMPARE(model->rowCount(), 18);
        QCOMPARE(object->property("total").toInt(), 30);
        QVERIFY(model->roleNames().values().contains("category"));
        // No paging: the model has nothing to load older lines with.
        QVERIFY(!QMetaObject::invokeMethod(object.get(), "loadOlder"));
        QVERIFY(!object->property("canLoadOlder").isValid());
        QVERIFY(!object->property("budgetHit").isValid());
    }
};

QTEST_GUILESS_MAIN(LogsModuleTest)
#include "logs_module_test.moc"
