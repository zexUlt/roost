// Linked into every test binary: a direct run (build/dev/bin/<test>) must not
// open windows or write a QML disk cache, as under ctest. Child processes such
// as roost and roostd inherit the variables. A value set explicitly is kept.

#include <QByteArray>
#include <QCoreApplication>
#include <QDir>
#include <QString>
#include <QTemporaryDir>
#include <QtGlobal>

namespace {

QString& DataDirectory() {
    static QString directory;
    return directory;
}

struct TestEnvironment {
    TestEnvironment() {
        if (qEnvironmentVariableIsEmpty("QT_QPA_PLATFORM")) {
            qputenv("QT_QPA_PLATFORM", "offscreen");
        }
        if (!qEnvironmentVariableIsSet("QML_DISABLE_DISK_CACHE")) {
            qputenv("QML_DISABLE_DISK_CACHE", "1");
        }
        if (!qEnvironmentVariableIsSet("ROOST_CODEX_EXECUTABLE")) {
            qputenv("ROOST_CODEX_EXECUTABLE", "roost-no-codex-in-tests");
        }
        // Where the claude adapter of a roostd started by a test reads
        // state.json. A path under the temp directory that nobody creates: no
        // test reads the real ~/.claude/jobs. A test of the detail sets a
        // directory of its own.
        if (!qEnvironmentVariableIsSet("ROOST_CLAUDE_JOBS_DIR")) {
            qputenv("ROOST_CLAUDE_JOBS_DIR",
                    QDir::cleanPath(
                        QDir::tempPath() + "/roost-test-no-jobs-" +
                        QString::number(QCoreApplication::applicationPid()))
                        .toUtf8());
        }
        // The managed settings of an organisation, which the claude adapter
        // reads for the status line. A path that nobody creates: no test
        // reads the real /etc/claude-code or /Library/Application Support.
        if (!qEnvironmentVariableIsSet("ROOST_CLAUDE_MANAGED_SETTINGS")) {
            qputenv("ROOST_CLAUDE_MANAGED_SETTINGS",
                    QDir::cleanPath(
                        QDir::tempPath() + "/roost-test-no-managed-" +
                        QString::number(QCoreApplication::applicationPid()) +
                        "/managed-settings.json")
                        .toUtf8());
        }
        // The data directory of roost (the adapter of the chat, the pictures
        // of a send). Without it a backend takes the real one, which on macOS
        // a changed HOME does not move. A directory of the temp directory,
        // removed at exit; a test of the detail sets one of its own.
        if (!qEnvironmentVariableIsSet("ROOST_DATA")) {
            // A random name: a binary killed by a timeout leaves its
            // directory, and a later one with the same pid must not get it.
            QTemporaryDir directory(QDir::tempPath() +
                                    "/roost-test-data-XXXXXX");
            directory.setAutoRemove(false);
            DataDirectory() = directory.path();
            qputenv("ROOST_DATA", DataDirectory().toUtf8());
            qAddPostRoutine([] { QDir(DataDirectory()).removeRecursively(); });
        }
        // Empty: the window makes no request for a newer release. A test of
        // the check sets a URL of its own.
        if (!qEnvironmentVariableIsSet("ROOST_TEST_UPDATES_URL")) {
            qputenv("ROOST_TEST_UPDATES_URL", "");
        }
    }
};

const TestEnvironment TEST_ENVIRONMENT;

}  // namespace
