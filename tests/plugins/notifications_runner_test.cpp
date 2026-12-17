// The runner of the commands of the notifications plugin: the real bash, in
// the limits the plugin promises (design.md §5, M8).

#include <QFile>
#include <QJsonDocument>
#include <QProcess>
#include <QScopeGuard>
#include <QSet>
#include <QTemporaryDir>
#include <QTest>
#include <QThread>

#include <signal.h>

#include <cerrno>
#include <cstring>
#include <vector>

#include "common/child_lifeline.hpp"
#include "helpers/scoped_env.hpp"
#include "notifications/backend/command_runner.hpp"

using namespace roost::notifications;
using roost::testing::ScopedEnv;

namespace {

constexpr int TIMEOUT_MS = 10000;

CommandJob Job(const QString& name, const QString& run) {
    return CommandJob{.Name = name,
                      .Run = run,
                      .Event = QStringLiteral("blocked"),
                      .Environment = QProcessEnvironment::systemEnvironment(),
                      .Input = {}};
}

// A pipe(2) that fails as a process out of descriptors does.
int PipeWithoutDescriptors(int[2]) {
    errno = EMFILE;
    return -1;
}

}  // namespace

class NotificationsRunnerTest : public QObject {
    Q_OBJECT

private:
    std::vector<CommandResult> Results_;

    CommandRunner::Done Collect() {
        return
            [this](const CommandResult& result) { Results_.push_back(result); };
    }

    // The command ends on its own EOF while the watchdog is stopped, its child
    // in the group has to die all the same. The watchdog is stopped by the
    // test from outside (`afterPoll` false: it sits in poll) or by itself right
    // after poll returned (`afterPoll` true: the window before it looks at
    // its parent).
    void CheckTheGroupDies(bool afterPoll) {
        if (afterPoll) {
            // Once: the forked watchdog has its own copy of the flag.
            roost::plugin::ChildLifeline::AFTER_POLL = [] {
                static bool stopped = false;
                if (!stopped) {
                    stopped = true;
                    ::kill(::getpid(), SIGSTOP);
                }
            };
        }
        const auto resetHook = qScopeGuard(
            [] { roost::plugin::ChildLifeline::AFTER_POLL = nullptr; });
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString pidPath = dir.filePath("sleep.pid");
        roost::plugin::ChildLifeline lifeline;
        QProcess command;
        QVERIFY(lifeline.Arm(command).has_value());
        command.start("/bin/sh", {"-c", "sleep 600 & echo $! > \"$1\"; wait",
                                  "sh", pidPath});
        QVERIFY(command.waitForStarted(TIMEOUT_MS));
        const auto commandPid = static_cast<pid_t>(command.processId());
        pid_t sleepPid = 0;
        pid_t watchdog = 0;
        const auto cleanup = qScopeGuard([&] {
            for (const pid_t pid : {sleepPid, watchdog}) {
                if (pid > 0) {
                    ::kill(pid, SIGKILL);
                }
            }
            ::kill(commandPid, SIGKILL);
            command.waitForFinished(TIMEOUT_MS);
        });
        QTRY_VERIFY_WITH_TIMEOUT(QFileInfo(pidPath).size() > 0, TIMEOUT_MS);
        QFile pidFile(pidPath);
        QVERIFY(pidFile.open(QIODevice::ReadOnly));
        sleepPid = pidFile.readAll().trimmed().toInt();
        QVERIFY(sleepPid > 0);

        // The other child of the command is the watchdog.
        QProcess pgrep;
        pgrep.start("pgrep", {"-P", QString::number(commandPid)});
        QVERIFY(pgrep.waitForFinished(TIMEOUT_MS));
        for (const QByteArray& line :
             pgrep.readAllStandardOutput().split('\n')) {
            if (const pid_t pid = line.toInt(); pid > 0 && pid != sleepPid) {
                watchdog = pid;
            }
        }
        QVERIFY(watchdog > 0);

        const auto states = [&] {
            QProcess ps;
            ps.start("ps", {"-o", "pid,ppid,pgid,stat,command", "-p",
                            QString("%1,%2").arg(sleepPid).arg(watchdog)});
            ps.waitForFinished(TIMEOUT_MS);
            return QString::fromLocal8Bit(ps.readAllStandardOutput());
        };
        if (afterPoll) {
            // The watchdog stops itself once the pipe has been polled.
            QTRY_VERIFY2_WITH_TIMEOUT(
                [&] {
                    QProcess ps;
                    ps.start("ps",
                             {"-o", "stat=", "-p", QString::number(watchdog)});
                    return ps.waitForFinished(TIMEOUT_MS) &&
                           ps.readAllStandardOutput().startsWith('T');
                }(),
                qPrintable(states()), TIMEOUT_MS);
        } else {
            QCOMPARE(::kill(watchdog, SIGSTOP), 0);
        }
        lifeline.Close();
        QCOMPARE(::kill(commandPid, SIGKILL), 0);
        QVERIFY(command.waitForFinished(TIMEOUT_MS));
        QCOMPARE(::kill(watchdog, SIGCONT), 0);
        // The wait is on the state, not the time; when it runs out, the
        // message says what the two processes were (a zombie, a stopped
        // watchdog, a group that was not killed), which a bare "false" in CI
        // does not (#944).
        const auto gone = [&] {
            return ::kill(sleepPid, 0) == -1 && errno == ESRCH;
        };
        QTRY_VERIFY2_WITH_TIMEOUT(gone(), qPrintable(states()), TIMEOUT_MS);
    }

private slots:
    void init() { Results_.clear(); }

    void OnlyTheLimitRunAtOnceTheRestWaitAndTheOverflowIsDropped() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString go = dir.filePath("go");
        const QString wait =
            QStringLiteral("while [ ! -e '%1' ]; do sleep 0.05; done").arg(go);
        CommandRunner runner(RunnerOptions{.MaxRunning = 2, .MaxQueued = 1},
                             Collect());

        QVERIFY(runner.Submit(Job("j1", wait)));
        QVERIFY(runner.Submit(Job("j2", wait)));
        QVERIFY(runner.Submit(Job("j3", wait)));
        // Two run, one waits, and the fourth has no place: its run is dropped.
        QVERIFY(!runner.Submit(Job("j4", wait)));
        QCOMPARE(runner.RunningCount(), 2);
        QCOMPARE(runner.QueuedCount(), 1);

        QFile release(go);
        QVERIFY(release.open(QIODevice::WriteOnly));
        release.close();
        QTRY_COMPARE_WITH_TIMEOUT(Results_.size(), std::size_t{3}, TIMEOUT_MS);
        QSet<QString> names;
        for (const CommandResult& result : Results_) {
            names.insert(result.Name);
            QCOMPARE(result.ExitCode, std::optional<int>(0));
            QVERIFY(result.Error.isEmpty());
        }
        QCOMPARE(names, (QSet<QString>{"j1", "j2", "j3"}));
        QCOMPARE(runner.RunningCount(), 0);
        QCOMPARE(runner.QueuedCount(), 0);
    }

    void OnlyTheEndOfTheStderrIsKept() {
        CommandRunner runner(RunnerOptions{}, Collect());
        QVERIFY(runner.Submit(Job(
            "noisy",
            "head -c 5000 /dev/zero | tr '\\0' a >&2; echo END >&2; exit 7")));
        QTRY_COMPARE_WITH_TIMEOUT(Results_.size(), std::size_t{1}, TIMEOUT_MS);
        QCOMPARE(Results_[0].ExitCode, std::optional<int>(7));
        QCOMPARE(Results_[0].Stderr.size(), 2000);
        QVERIFY(Results_[0].Stderr.endsWith("aaaEND\n"));
    }

    void TheStderrIsCutAtACharacterNotInsideOne() {
        // Ten bytes of five characters, seven kept: the cut falls inside the
        // second character, and the tail starts after it.
        CommandRunner runner(RunnerOptions{.StderrBytes = 7}, Collect());
        // Octal escapes: the arguments of a process are recoded by Qt on macOS.
        QVERIFY(runner.Submit(
            Job("utf",
                "printf '\\303\\251\\303\\251\\303\\251\\303\\251\\303\\251' "
                ">&2")));
        QTRY_COMPARE_WITH_TIMEOUT(Results_.size(), std::size_t{1}, TIMEOUT_MS);
        QCOMPARE(Results_[0].Stderr,
                 QString::fromUtf8("\xc3\xa9\xc3\xa9\xc3\xa9"));
    }

    void ACommandThatExitedBeforeTheTimeoutIsReportedAsExited() {
        // The loop is held while the command exits and the timer expires, so
        // that both are due at once: whichever the loop takes first, the
        // command exited with 5 and did not time out.
        CommandRunner runner(
            RunnerOptions{.Timeout = std::chrono::milliseconds(200)},
            Collect());
        QVERIFY(runner.Submit(Job("quick", "exit 5")));
        QThread::msleep(600);
        QTRY_COMPARE_WITH_TIMEOUT(Results_.size(), std::size_t{1}, TIMEOUT_MS);
        QCOMPARE(Results_[0].ExitCode, std::optional<int>(5));
        QVERIFY(Results_[0].Error.isEmpty());
    }

    void ACommandThatCannotStartIsAResultNotASilence() {
        const ScopedEnv path("PATH", "/nonexistent");
        CommandRunner runner(RunnerOptions{}, Collect());
        QVERIFY(runner.Submit(Job("lost", "true")));
        QTRY_COMPARE_WITH_TIMEOUT(Results_.size(), std::size_t{1}, TIMEOUT_MS);
        QCOMPARE(Results_[0].Error, "failed to start");
        QVERIFY(!Results_[0].ExitCode);
        QCOMPARE(runner.RunningCount(), 0);
    }

    // The reason of the system is in the result, not only that there was no
    // pipe.
    void ACommandWithoutAPipeForItsLifelineSaysWhy() {
        CommandRunner runner(RunnerOptions{.Pipe = &PipeWithoutDescriptors},
                             Collect());
        QVERIFY(runner.Submit(Job("lost", "true")));
        QTRY_COMPARE_WITH_TIMEOUT(Results_.size(), std::size_t{1}, TIMEOUT_MS);
        QCOMPARE(Results_[0].Error, "failed to start");
        QVERIFY(!Results_[0].ExitCode);
        QCOMPARE(Results_[0].Stderr,
                 QStringLiteral("no pipe for the lifeline of the command: ") +
                     QString::fromLocal8Bit(std::strerror(EMFILE)));
        QCOMPARE(runner.RunningCount(), 0);
    }

    // The backend closes the lifeline itself when a command ends: what the
    // command left in the background (`run: "foo &"`) must survive that.
    void ABackgroundProcessOutlivesTheCommandThatEndedNormally() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString sleepPath = dir.filePath("sleep.pid");
        const QString groupPath = dir.filePath("group.pid");
        pid_t sleepPid = 0;
        const auto cleanup = qScopeGuard([&] {
            if (sleepPid > 0) {
                ::kill(sleepPid, SIGKILL);
            }
        });
        CommandRunner runner(RunnerOptions{}, Collect());
        // The command is the leader of its group, so $$ is the group id.
        QVERIFY(runner.Submit(
            Job("bg", QStringLiteral("sleep 600 >/dev/null 2>&1 & echo $! > "
                                     "'%1'; echo $$ > '%2'")
                          .arg(sleepPath, groupPath))));
        QTRY_COMPARE_WITH_TIMEOUT(Results_.size(), std::size_t{1}, TIMEOUT_MS);
        QCOMPARE(Results_[0].ExitCode, std::optional<int>(0));
        const auto readPid = [](const QString& path) {
            QFile file(path);
            return file.open(QIODevice::ReadOnly)
                       ? file.readAll().trimmed().toInt()
                       : 0;
        };
        sleepPid = readPid(sleepPath);
        const int group = readPid(groupPath);
        QVERIFY(sleepPid > 0);
        QVERIFY(group > 0);

        // The watchdog has seen the close when only the sleep is left in the
        // group. If it had killed the group, nothing would be left at all.
        QTRY_VERIFY_WITH_TIMEOUT(
            [&] {
                QProcess pgrep;
                pgrep.start("pgrep", {"-g", QString::number(group)});
                return pgrep.waitForFinished(TIMEOUT_MS) &&
                       pgrep.readAllStandardOutput().trimmed().toInt() ==
                           sleepPid;
            }(),
            TIMEOUT_MS);
        QCOMPARE(::kill(sleepPid, 0), 0);
    }

    // The command leaves on its own EOF before the watchdog looks: its child
    // in the group has to die all the same. The watchdog is stopped until the
    // command is gone, which is the order of that race.
    void TheGroupDiesWhenTheCommandEndedBeforeTheWatchdogLooked() {
        CheckTheGroupDies(false);
    }

    // The same, with the watchdog stopped between poll and the look at its
    // parent: it must not take the gone command for nothing to guard (#944).
    void TheGroupDiesWhenTheCommandEndedAfterThePollOfTheWatchdog() {
        CheckTheGroupDies(true);
    }
};

QTEST_GUILESS_MAIN(NotificationsRunnerTest)
#include "notifications_runner_test.moc"
