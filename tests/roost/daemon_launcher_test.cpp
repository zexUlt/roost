// DaemonLauncher with a real Api and the real roostd binary: it starts roostd
// when an attempt finds nobody at the socket (no file, or a stale one), and
// never when a server answers, a refusing one included. The roostd it starts
// is detached into a session of its own, so every case ends by stopping it by
// the pid in its lock file (DetachedDaemons).

#include <QDir>
#include <QFile>
#include <QProcess>
#include <QScopeGuard>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QTest>

#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>

#include <atomic>
#include <chrono>
#include <cstring>
#include <memory>
#include <utility>
#include <vector>

#include "api/api.hpp"
#include "helpers/detached_daemons.hpp"
#include "helpers/refusing_server.hpp"
#include "helpers/roostd_process.hpp"
#include "helpers/scoped_env.hpp"
#include "roost/daemon_launcher.hpp"

using namespace roost;
using namespace std::chrono_literals;

namespace {

constexpr int TIMEOUT_MS = 20000;

api::ApiOptions FastRetry() {
    return {.FirstReconnectDelay = 20ms, .MaxReconnectDelay = 40ms};
}

// How many roostd processes run with the log of this directory on their
// command line (the launcher passes `--log <dir>/run/roostd.log`).
int CountDaemons(const QString& dir) {
    QProcess pgrep;
    pgrep.start("pgrep", {"-f", dir + "/run/roostd.log"});
    pgrep.waitForFinished(TIMEOUT_MS);
    int count = 0;
    for (const QByteArray& line : pgrep.readAllStandardOutput().split('\n')) {
        count += line.trimmed().isEmpty() ? 0 : 1;
    }
    return count;
}

}  // namespace

class DaemonLauncherTest : public QObject {
    Q_OBJECT

private:
    QString Socket() const { return Dir_->filePath("run/roostd.sock"); }
    QString Lock() const { return Socket() + ".lock"; }

    DaemonLauncher::Command Command() const {
        return {QStringLiteral(ROOSTD_PATH),
                {"--log", Dir_->filePath("run/roostd.log")},
                Dir_->filePath("run/roostd.start.log")};
    }

    // Counts the starts, and starts for real unless `spawn` is off.
    DaemonLauncher::StartFunction Counting(bool spawn = true) {
        return [this, spawn](const DaemonLauncher::Command& command)
                   -> std::expected<void, QString> {
            ++Starts_;
            if (!spawn) {
                return {};
            }
            return DaemonLauncher::StartDetached(command);
        };
    }

    QTemporaryDir* Dir_ = nullptr;
    std::unique_ptr<QTemporaryDir> Owned_;
    std::unique_ptr<testing::DetachedDaemons> Daemons_;
    std::vector<std::unique_ptr<testing::ScopedEnv>> Env_;
    std::atomic<int> Starts_ = 0;

private slots:
    void init() {
        Owned_ = std::make_unique<QTemporaryDir>();
        Dir_ = Owned_.get();
        QVERIFY(Dir_->isValid());
        QVERIFY(QDir(Dir_->path()).mkpath("run"));
        QVERIFY(QDir(Dir_->path()).mkpath("plugins"));
        QVERIFY(QDir(Dir_->path()).mkpath("home"));
        QFile::setPermissions(Dir_->filePath("run"), QFile::ReadOwner |
                                                         QFile::WriteOwner |
                                                         QFile::ExeOwner);
        // What the started roostd (and the window) read, as in the window.
        Env_.clear();
        for (const auto& [name, value] :
             {std::pair{"ROOST_SOCKET", Socket()},
              std::pair{"ROOST_CONFIG", Dir_->filePath("config")},
              std::pair{"ROOST_PLUGINS_PATH", Dir_->filePath("plugins")},
              std::pair{"HOME", Dir_->filePath("home")}}) {
            Env_.push_back(
                std::make_unique<testing::ScopedEnv>(name, value.toUtf8()));
        }
        Starts_ = 0;
        Daemons_ =
            std::make_unique<testing::DetachedDaemons>(QStringList{Lock()});
    }

    void cleanup() {
        Daemons_.reset();
        Env_.clear();
        // Nothing of this case is left running. A roostd that dies early may
        // still be exiting when the case ends: it has to be gone in time.
        QTRY_COMPARE_WITH_TIMEOUT(CountDaemons(Dir_->path()), 0, TIMEOUT_MS);
        Owned_.reset();
    }

    void StartsRoostdWhenThereIsNoSocket() {
        api::Api api(FastRetry());
        DaemonLauncher launcher(
            api, Command(), DaemonLauncher::DEFAULT_START_TIMEOUT, Counting());
        QSignalSpy connected(&api, &api::Api::Connected);
        QSignalSpy starting(&launcher, &DaemonLauncher::StartingChanged);
        QVERIFY(!QFile::exists(Socket()));
        api.Connect(Socket());
        QVERIFY(!connected.isEmpty() || connected.wait(TIMEOUT_MS));
        QCOMPARE(Starts_.load(), 1);
        QVERIFY(!launcher.Starting());
        // True, then false once connected.
        QCOMPARE(starting.size(), 2);
        QVERIFY(starting.at(0).at(0).toBool());
        const qint64 pid = testing::DetachedDaemons::PidOf(Lock());
        QVERIFY(testing::DetachedDaemons::IsAlive(pid));
        QCOMPARE(CountDaemons(Dir_->path()), 1);
        QTRY_VERIFY_WITH_TIMEOUT(
            QFile::exists(Dir_->filePath("run/roostd.log")), TIMEOUT_MS);
    }

    void StartsRoostdOverAStaleSocketFile() {
        // A socket file that nobody listens on: bind, close, leave the file.
        const int fd = ::socket(AF_UNIX, SOCK_STREAM, 0);
        if (fd < 0) {
            QFAIL("no socket");
        }
        sockaddr_un address{};
        address.sun_family = AF_UNIX;
        const QByteArray path = QFile::encodeName(Socket());
        QVERIFY(static_cast<size_t>(path.size()) < sizeof(address.sun_path));
        std::memcpy(address.sun_path, path.constData(),
                    static_cast<size_t>(path.size()));
        QCOMPARE(
            ::bind(fd, reinterpret_cast<sockaddr*>(&address), sizeof(address)),
            0);
        ::close(fd);
        QVERIFY(QFile::exists(Socket()));

        api::Api api(FastRetry());
        DaemonLauncher launcher(
            api, Command(), DaemonLauncher::DEFAULT_START_TIMEOUT, Counting());
        QSignalSpy noListener(&api, &api::Api::NoListener);
        QSignalSpy connected(&api, &api::Api::Connected);
        api.Connect(Socket());
        QVERIFY(!connected.isEmpty() || connected.wait(TIMEOUT_MS));
        QVERIFY(!noListener.isEmpty());
        QCOMPARE(Starts_.load(), 1);
        QVERIFY(testing::DetachedDaemons::IsAlive(
            testing::DetachedDaemons::PidOf(Lock())));
    }

    void DoesNotStartWhenARoostdAnswers() {
        testing::RoostdProcess daemon;
        QVERIFY(daemon.Start(ROOSTD_PATH));
        api::Api api(FastRetry());
        DaemonLauncher launcher(
            api, Command(), DaemonLauncher::DEFAULT_START_TIMEOUT, Counting());
        QSignalSpy connected(&api, &api::Api::Connected);
        QSignalSpy noListener(&api, &api::Api::NoListener);
        api.Connect(daemon.SocketPath());
        // The signal may be said inside Connect: look at the spy before
        // waiting.
        QVERIFY(!connected.isEmpty() || connected.wait(TIMEOUT_MS));
        QTest::qWait(300);
        QCOMPARE(Starts_.load(), 0);
        QVERIFY(noListener.isEmpty());
    }

    void DoesNotStartForAServerThatRefuses() {
        testing::RefusingServer server;
        QVERIFY(server.Listen(Socket()));
        api::Api api(FastRetry());
        DaemonLauncher launcher(
            api, Command(), DaemonLauncher::DEFAULT_START_TIMEOUT, Counting());
        QSignalSpy refused(&api, &api::Api::Refused);
        QSignalSpy noListener(&api, &api::Api::NoListener);
        api.Connect(Socket());
        QVERIFY(!refused.isEmpty() || refused.wait(TIMEOUT_MS));
        QTest::qWait(300);
        QCOMPARE(Starts_.load(), 0);
        QVERIFY(noListener.isEmpty());
        QVERIFY(!launcher.Starting());
    }

    // The Api reports NoListener on every retry while the new roostd comes up;
    // only the first starts a process. Once the attempt is over (here: it
    // never came up) the next report starts again. The log of the starts and
    // of the ends of the attempts must alternate: no start inside an attempt.
    void StartsOncePerAttempt() {
        api::Api api(FastRetry());
        DaemonLauncher launcher(api, Command(), 1s, Counting(false));
        QStringList log;
        connect(
            &launcher, &DaemonLauncher::StartingChanged, this,
            [&log](bool starting) { log.append(starting ? "begin" : "end"); });
        // Reports that came inside an attempt and started nothing. How many
        // reports fit in an attempt depends on the speed of the machine, so
        // the test waits for them instead of comparing the counts. The
        // launcher connected to NoListener in its constructor, before this
        // lambda, and both are direct calls in one thread: its slot (and the
        // start it may count) has run when this one does.
        int insideAttempt = 0;
        int startsSeen = 0;
        connect(&api, &api::Api::NoListener, this,
                [&insideAttempt, &startsSeen, &launcher, this] {
                    const int now = Starts_.load();
                    if (now == startsSeen && launcher.Starting()) {
                        ++insideAttempt;
                    }
                    startsSeen = now;
                });
        api.Connect(Socket());
        QTRY_VERIFY_WITH_TIMEOUT(insideAttempt >= 5, TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(log.size() >= 4, TIMEOUT_MS);
        const int starts = Starts_.load();
        QVERIFY(starts >= 2);
        for (int i = 0; i < log.size(); ++i) {
            QCOMPARE(log.at(i), i % 2 == 0 ? QString("begin") : QString("end"));
        }
        // One start per begin (the one in flight may not have logged yet).
        QVERIFY(starts - (log.size() + 1) / 2 <= 0);
    }

    // Two windows at once: each starts a roostd, the socket lock leaves one,
    // and both connect to it.
    void TwoWindowsLeaveOneRoostd() {
        api::Api first(FastRetry());
        api::Api second(FastRetry());
        DaemonLauncher firstLauncher(first, Command(),
                                     DaemonLauncher::DEFAULT_START_TIMEOUT,
                                     Counting());
        DaemonLauncher secondLauncher(second, Command(),
                                      DaemonLauncher::DEFAULT_START_TIMEOUT,
                                      Counting());
        QSignalSpy firstConnected(&first, &api::Api::Connected);
        QSignalSpy secondConnected(&second, &api::Api::Connected);
        first.Connect(Socket());
        second.Connect(Socket());
        QTRY_VERIFY_WITH_TIMEOUT(!firstConnected.isEmpty(), TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(!secondConnected.isEmpty(), TIMEOUT_MS);
        QCOMPARE(Starts_.load(), 2);
        const qint64 pid = testing::DetachedDaemons::PidOf(Lock());
        QVERIFY(testing::DetachedDaemons::IsAlive(pid));
        // The loser has left, the holder of the lock is the one that is left.
        QTRY_COMPARE_WITH_TIMEOUT(CountDaemons(Dir_->path()), 1, TIMEOUT_MS);
        QCOMPARE(testing::DetachedDaemons::PidOf(Lock()), pid);
        QVERIFY(testing::DetachedDaemons::IsAlive(pid));
    }

    // A roostd that refuses (here: the directory of the socket is open to
    // others) gives the reason it added to the start log and is not started
    // again, however often the Api finds nobody.
    void ARefusingRoostdIsStartedOnce() {
        QVERIFY(QFile::setPermissions(Dir_->filePath("run"),
                                      QFile::ReadOwner | QFile::WriteOwner |
                                          QFile::ExeOwner | QFile::ReadGroup |
                                          QFile::ExeGroup | QFile::ReadOther |
                                          QFile::ExeOther));
        api::Api api(FastRetry());
        DaemonLauncher launcher(
            api, Command(), DaemonLauncher::DEFAULT_START_TIMEOUT, Counting());
        QSignalSpy noListener(&api, &api::Api::NoListener);
        api.Connect(Socket());
        QTRY_VERIFY_WITH_TIMEOUT(launcher.GaveUp(), TIMEOUT_MS);
        QVERIFY2(launcher.Failure().startsWith("roostd did not start: ") &&
                     launcher.Failure().endsWith("chmod 700 it. Then press "
                                                 "Retry."),
                 qPrintable(launcher.Failure()));
        QVERIFY(!launcher.Starting());
        const qsizetype seen = noListener.size();
        QTRY_VERIFY_WITH_TIMEOUT(noListener.size() >= seen + 3, TIMEOUT_MS);
        QCOMPARE(Starts_.load(), 1);
        QVERIFY(!QFile::exists(Lock()));
    }

    // A line of an earlier start is not the reason of this one, even when
    // this one writes nothing and its pid is the same (here: any line).
    void ALineOfAnEarlierStartIsNotTheReason() {
        const QString startLog = Dir_->filePath("run/roostd.start.log");
        api::Api api(FastRetry());
        DaemonLauncher::Command command{
            QStringLiteral("/bin/sh"), {"-c", "exit 78"}, startLog};
        DaemonLauncher launcher(api, command,
                                DaemonLauncher::DEFAULT_START_TIMEOUT,
                                [](const DaemonLauncher::Command& real)
                                    -> std::expected<void, QString> {
                                    return DaemonLauncher::StartDetached(real);
                                });
        QFile earlier(startLog);
        QVERIFY(earlier.open(QIODevice::WriteOnly));
        earlier.write("an earlier start said this\n");
        earlier.close();
        api.Connect(Socket());
        QTRY_VERIFY_WITH_TIMEOUT(launcher.GaveUp(), TIMEOUT_MS);
        QCOMPARE(launcher.Failure(), "roostd did not start: see " + startLog +
                                         ". Then press Retry.");
    }

    // Without a critical line the last one, cut to fit the banner; lines of
    // another roostd are not this start's.
    void ALongLastLineIsCut() {
        api::Api api(FastRetry());
        DaemonLauncher::Command command{
            QStringLiteral("/bin/sh"),
            {"-c",
             "printf '%05000d\\n' 0 >&2; "
             "echo '2026-01-01T00:00:00.000 pid=1 C roostd: not mine' >&2; "
             "exit 78"},
            Dir_->filePath("run/roostd.start.log")};
        DaemonLauncher launcher(
            api, command, DaemonLauncher::DEFAULT_START_TIMEOUT, Counting());
        api.Connect(Socket());
        QTRY_VERIFY_WITH_TIMEOUT(launcher.GaveUp(), TIMEOUT_MS);
        QCOMPARE(launcher.Failure(),
                 "roostd did not start: " + QString(1000, u'0') +
                     ". Then press Retry.");
    }

    // roostd without a home directory: Retry would pass it the same
    // environment, so the banner does not offer it.
    void WithoutAHomeTheBannerSaysToRestartRoost() {
        api::Api api(FastRetry());
        DaemonLauncher::Command command = Command();
        QProcessEnvironment environment =
            QProcessEnvironment::systemEnvironment();
        environment.remove("HOME");
        environment.remove("ROOST_CONFIG");
        environment.remove("XDG_CONFIG_HOME");
        command.Environment = environment;
        DaemonLauncher launcher(
            api, command, DaemonLauncher::DEFAULT_START_TIMEOUT, Counting());
        api.Connect(Socket());
        QTRY_VERIFY_WITH_TIMEOUT(launcher.GaveUp(), TIMEOUT_MS);
        QCOMPARE(launcher.Failure(),
                 QString("roostd did not start: HOME is not set to a home "
                         "directory; set ROOST_CONFIG, then restart roost."));
    }

    // The parent of the socket directory is not there yet: roostd says so (the
    // start log is in the temporary directory meanwhile) and is started again
    // until it is.
    void AMissingParentIsRetriedUntilItAppears() {
        const QString socket = Dir_->filePath("later/run/roostd.sock");
        testing::ScopedEnv socketEnv("ROOST_SOCKET", socket.toUtf8());
        testing::DetachedDaemons daemons({socket + ".lock"});
        DaemonLauncher::Command command = Command();
        command.StartLog = Dir_->filePath("later/run/roostd.start.log");
        api::Api api(FastRetry());
        QSignalSpy connected(&api, &api::Api::Connected);
        DaemonLauncher launcher(api, command, 2s, Counting());
        api.Connect(socket);
        QTRY_VERIFY_WITH_TIMEOUT(launcher.Failure().contains("cannot create"),
                                 TIMEOUT_MS);
        QVERIFY(!launcher.GaveUp());
        const QString named = launcher.Failure().section("; see ", 1);
        QVERIFY2(QFileInfo(named).isFile(), qPrintable(launcher.Failure()));
        QCOMPARE(QFileInfo(named).absolutePath(), QDir::tempPath());
        QCOMPARE(
            QFile::permissions(named) & (QFile::ReadGroup | QFile::WriteGroup |
                                         QFile::ReadOther | QFile::WriteOther),
            QFile::Permissions());
        QVERIFY(QDir().mkpath(Dir_->filePath("later")));
        QTRY_VERIFY_WITH_TIMEOUT(!connected.isEmpty(), TIMEOUT_MS);
        QVERIFY(QFile::remove(named));
    }

    // A socket directory closed for writing: no start log there, roostd still
    // runs and names what failed.
    void AReadOnlySocketDirectoryStillGivesTheReason() {
        if (::geteuid() == 0) {
            QSKIP("root writes into a read-only directory");
        }
        const QString run = Dir_->filePath("run");
        QVERIFY(QFile::setPermissions(run, QFile::ReadOwner | QFile::ExeOwner));
        const auto restore = qScopeGuard([this, &run] {
            // The launcher starts roostd again after a failure. One that is
            // still starting must not see a directory it can write to: it
            // would run on, and nothing stops it.
            // cleanup() reports the one that stays.
            (void)QTest::qWaitFor(
                [this] { return CountDaemons(Dir_->path()) == 0; }, TIMEOUT_MS);
            QFile::setPermissions(
                run, QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner);
        });
        api::Api api(FastRetry());
        DaemonLauncher launcher(api, Command(), 2s, Counting());
        api.Connect(Socket());
        QTRY_VERIFY_WITH_TIMEOUT(launcher.Failure().contains("; see "),
                                 TIMEOUT_MS);
        QVERIFY2(launcher.Failure().contains("roostd.sock"),
                 qPrintable(launcher.Failure()));
        const QString named = launcher.Failure().section("; see ", 1);
        QVERIFY2(QFileInfo(named).isFile(), qPrintable(launcher.Failure()));
        QVERIFY(QFile::remove(named));
    }

    // The directory of the socket is another user's: nothing is written there,
    // roostd refuses and says why.
    void AForeignSocketDirectoryIsARefusal() {
        if (::geteuid() == 0) {
            QSKIP("/usr is this user's");
        }
        testing::ScopedEnv socketEnv("ROOST_SOCKET", "/usr/roostd.sock");
        DaemonLauncher::Command command = Command();
        command.StartLog = QStringLiteral("/usr/roostd.start.log");
        const QStringList logs{QStringLiteral("roostd.start.*.log")};
        const QStringList before = QDir::temp().entryList(logs);
        api::Api api(FastRetry());
        DaemonLauncher launcher(
            api, command, DaemonLauncher::DEFAULT_START_TIMEOUT, Counting());
        api.Connect(QStringLiteral("/usr/roostd.sock"));
        QTRY_VERIFY_WITH_TIMEOUT(launcher.GaveUp(), TIMEOUT_MS);
        QCOMPARE(launcher.Failure(),
                 QString("roostd did not start: /usr belongs to another user. "
                         "Then press Retry."));
        // Its start log was the one in the temporary directory.
        for (const QString& name : QDir::temp().entryList(logs)) {
            if (!before.contains(name)) {
                QVERIFY(QFile::remove(QDir::temp().filePath(name)));
            }
        }
    }

    // roostd outlives the window: a process that starts it and ends as the
    // window does, its application destroyed, leaves it running.
    void RoostdOutlivesTheProcessThatStartedIt() {
        QProcess window;
        window.start(QStringLiteral(DETACHING_WINDOW_PATH),
                     {QStringLiteral(ROOSTD_PATH),
                      Dir_->filePath("run/roostd.log"), Lock()});
        QVERIFY(window.waitForFinished(TIMEOUT_MS));
        QCOMPARE(window.exitStatus(), QProcess::NormalExit);
        QCOMPARE(window.exitCode(), 0);
        // DetachedDaemons stops it, whether this holds or not.
        QVERIFY(testing::DetachedDaemons::IsAlive(
            testing::DetachedDaemons::PidOf(Lock())));
    }

    // Any other exit may pass: roostd is started again after the timeout, and
    // the failure names the last critical line.
    void AnotherExitIsRetried() {
        api::Api api(FastRetry());
        DaemonLauncher::Command command{
            QStringLiteral("/bin/sh"),
            {"-c",
             "echo \"2026-01-01T00:00:00.000 pid=$$ C roostd: no luck\" >&2; "
             "echo trailing >&2; exit 1"},
            Dir_->filePath("run/roostd.start.log")};
        DaemonLauncher launcher(api, command, 500ms, Counting());
        api.Connect(Socket());
        QTRY_VERIFY_WITH_TIMEOUT(Starts_.load() >= 2, TIMEOUT_MS);
        QVERIFY(!launcher.GaveUp());
        QCOMPARE(launcher.Failure(),
                 "roostd did not start: no luck; see " + command.StartLog);
    }

    // RetryNow does not wait for the backoff.
    void RetryNowAttemptsAtOnce() {
        api::Api api({.FirstReconnectDelay = 1h, .MaxReconnectDelay = 1h});
        QSignalSpy noListener(&api, &api::Api::NoListener);
        // Said after the retry is scheduled.
        QSignalSpy disconnected(&api, &api::Api::Disconnected);
        api.Connect(Socket());
        QTRY_COMPARE_WITH_TIMEOUT(disconnected.size(), 1, TIMEOUT_MS);
        QCOMPARE(noListener.size(), 1);
        api.RetryNow();
        QTRY_COMPARE_WITH_TIMEOUT(noListener.size(), 2, TIMEOUT_MS);
    }

    // The program that does not exist: a failed start with the reason, no
    // start in flight, and the next NoListener tries again.
    void AProgramThatCannotStartIsAFailure() {
        api::Api api(FastRetry());
        DaemonLauncher launcher(
            api, {QStringLiteral("/nonexistent/roostd"), {}, QString()},
            DaemonLauncher::DEFAULT_START_TIMEOUT,
            [this](const DaemonLauncher::Command& command) {
                ++Starts_;
                return DaemonLauncher::StartDetached(command);
            });
        api.Connect(Socket());
        QTRY_VERIFY_WITH_TIMEOUT(Starts_.load() >= 2, TIMEOUT_MS);
        QVERIFY2(launcher.Failure().startsWith("Could not start roostd: "),
                 qPrintable(launcher.Failure()));
        QVERIFY(!launcher.Starting());
    }

    // The reason a start gives is the failure the window shows, word for word.
    void TheReasonOfAFailedStartIsTheFailure() {
        api::Api api(FastRetry());
        int calls = 0;
        DaemonLauncher launcher(
            api, Command(), DaemonLauncher::DEFAULT_START_TIMEOUT,
            [&calls](const DaemonLauncher::Command&)
                -> std::expected<void, QString> {
                ++calls;
                return std::unexpected(QStringLiteral("no such luck"));
            });
        api.Connect(Socket());
        QTRY_VERIFY_WITH_TIMEOUT(calls >= 1, TIMEOUT_MS);
        QCOMPARE(launcher.Failure(),
                 QStringLiteral("Could not start roostd: no such luck"));
        QVERIFY(!launcher.Starting());
    }

    // A success clears the failure.
    void AConnectionClearsTheFailure() {
        api::Api api(FastRetry());
        int calls = 0;
        DaemonLauncher launcher(
            api, Command(), DaemonLauncher::DEFAULT_START_TIMEOUT,
            [&calls](const DaemonLauncher::Command& command)
                -> std::expected<void, QString> {
                if (++calls == 1) {
                    return std::unexpected(QStringLiteral("first one fails"));
                }
                return DaemonLauncher::StartDetached(command);
            });
        QSignalSpy connected(&api, &api::Api::Connected);
        api.Connect(Socket());
        QVERIFY(!connected.isEmpty() || connected.wait(TIMEOUT_MS));
        QVERIFY(calls >= 2);
        QVERIFY2(launcher.Failure().isEmpty(), qPrintable(launcher.Failure()));
    }

    void TheAppImageIsUsedOnlyInsideItsAppDir_data() {
        QTest::addColumn<QString>("appImage");
        QTest::addColumn<QString>("appDir");
        QTest::addColumn<QString>("executableDir");
        QTest::addColumn<bool>("viaAppImage");
        QTest::newRow("inside") << "/x/Roost.AppImage" << "/tmp/.mount_a"
                                << "/tmp/.mount_a/usr/bin" << true;
        QTest::newRow("same dir") << "/x/Roost.AppImage" << "/tmp/.mount_a"
                                  << "/tmp/.mount_a/" << true;
        QTest::newRow("no appdir")
            << "/x/Roost.AppImage" << QString() << "/opt/roost/bin" << false;
        QTest::newRow("no appimage") << QString() << "/tmp/.mount_a"
                                     << "/tmp/.mount_a/usr/bin" << false;
        QTest::newRow("outside") << "/x/Roost.AppImage" << "/tmp/.mount_a"
                                 << "/opt/roost/bin" << false;
        QTest::newRow("sibling prefix")
            << "/x/Roost.AppImage" << "/tmp/.mount_a" << "/tmp/.mount_ab/bin"
            << false;
    }

    void TheAppImageIsUsedOnlyInsideItsAppDir() {
        QFETCH(QString, appImage);
        QFETCH(QString, appDir);
        QFETCH(QString, executableDir);
        QFETCH(bool, viaAppImage);
        const auto command = DaemonLauncher::CommandFor(
            "/run/roostd.sock", appImage, appDir, executableDir);
        if (viaAppImage) {
            QCOMPARE(command.Program, appImage);
            QCOMPARE(command.Arguments.first(), QString("--roostd"));
        } else {
            QCOMPARE(command.Program, executableDir + "/roostd");
            QVERIFY(!command.Arguments.contains("--roostd"));
        }
        QVERIFY(command.Arguments.contains("/run/roostd.log"));
        QCOMPARE(command.StartLog, QString("/run/roostd.start.log"));
    }

    // --no-spawn is the absence of a launcher: nobody is started.
    void WithoutALauncherNothingIsStarted() {
        api::Api api(FastRetry());
        QSignalSpy noListener(&api, &api::Api::NoListener);
        api.Connect(Socket());
        QTRY_VERIFY_WITH_TIMEOUT(noListener.size() >= 3, TIMEOUT_MS);
        QTest::qWait(300);
        QVERIFY(!QFile::exists(Socket()));
        QVERIFY(!QFile::exists(Lock()));
        QCOMPARE(CountDaemons(Dir_->path()), 0);
    }
};

QTEST_MAIN(DaemonLauncherTest)
#include "daemon_launcher_test.moc"
