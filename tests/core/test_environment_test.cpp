// The test binaries set their own environment (helpers/test_environment.cpp).
// Run under ctest twice: with the variables set, and with them removed.

#include <QDir>
#include <QFileInfo>
#include <QGuiApplication>
#include <QTest>

#include <cstdio>

class TestEnvironmentTest : public QObject {
    Q_OBJECT

private slots:
    void PlatformIsOffscreen() {
        QCOMPARE(QGuiApplication::platformName(), QString("offscreen"));
    }
    void DiskCacheIsDisabled() {
        QCOMPARE(qgetenv("QML_DISABLE_DISK_CACHE"), QByteArray("1"));
    }
    // The claude adapter of a roostd a test starts must not read the real
    // ~/.claude/jobs.
    void JobsDirIsNotTheRealOne() {
        const QByteArray dir = qgetenv("ROOST_CLAUDE_JOBS_DIR");
        QVERIFY(!dir.isEmpty());
        QVERIFY(!QDir(QString::fromUtf8(dir)).exists());
        QVERIFY(!QString::fromUtf8(dir).startsWith(QDir::homePath()));
    }
    // The claude adapter of a roostd a test starts must not read the real
    // managed settings of the system.
    void ManagedSettingsAreNotTheRealOnes() {
        const QString path =
            QString::fromUtf8(qgetenv("ROOST_CLAUDE_MANAGED_SETTINGS"));
        QVERIFY(!path.isEmpty());
        QVERIFY(path.startsWith(QDir::tempPath()));
        QVERIFY(!QFileInfo::exists(path));
    }
    // A backend of a test must not keep its files (the pictures of the chat)
    // in the real data directory of the person.
    void DataDirIsNotTheRealOne() {
        const QString dir = QString::fromUtf8(qgetenv("ROOST_DATA"));
        QVERIFY(!dir.isEmpty());
        QVERIFY(dir.startsWith(QDir::tempPath()));
        QVERIFY(!dir.contains("Application Support"));
    }
    // Empty, not unset: the window makes no request for a newer release.
    void UpdateCheckIsOff() {
        QVERIFY(qEnvironmentVariableIsSet("ROOST_TEST_UPDATES_URL"));
        QVERIFY(qEnvironmentVariableIsEmpty("ROOST_TEST_UPDATES_URL"));
    }
};

// Not QTEST_MAIN: when the guard is broken, QGuiApplication would load the
// native platform plugin. Fail before that, so no window or Dock icon appears.
int main(int argc, char** argv) {
    if (qgetenv("QT_QPA_PLATFORM") != "offscreen") {
        std::fputs("QT_QPA_PLATFORM is not offscreen\n", stderr);
        return 1;
    }
    QGuiApplication app(argc, argv);
    TestEnvironmentTest test;
    return QTest::qExec(&test, argc, argv);
}

#include "test_environment_test.moc"
