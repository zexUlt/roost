// Roost.logs (qml_api/logs.hpp): the log files, and the warnings and errors
// that are unseen, from the window's own handler and from roostd (the real
// roostd, over the real Api), with the base that markSeen sets; and the
// category roost.plugin.<id> of the QML files of a plugin. Temporary
// directories only.

#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QJsonObject>
#include <QLocalSocket>
#include <QQmlComponent>
#include <QQmlEngine>
#include <QQmlExtensionPlugin>
#include <QRegularExpression>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QTest>
#include <QThread>

#include <chrono>
#include <memory>
#include <thread>

#include "api/api.hpp"
#include "api/api_test_support.hpp"
#include "core/log_handler.hpp"
#include "core/log_sink.hpp"
#include "core/protocol.hpp"
#include "helpers/roostd_process.hpp"
#include "helpers/scoped_env.hpp"
#include "qml_api/logs.hpp"
#include "qml_api/roost_singleton.hpp"

using namespace roost;
using namespace roost::api_test;

// The static plugin of module Roost.Api, linked into this executable.
Q_IMPORT_QML_PLUGIN(Roost_ApiPlugin)

namespace {

// The bytes of a frame that is longer than any frame may be: roostd closes the
// connection and logs a warning.
const QByteArray OVERSIZED_FRAME("\x7f\xff\xff\xff\0", 5);

// How often the Logs under test look at the window's counter.
constexpr int FAST_POLL_MS = 20;

// The `since` of a roostd that started long before the window (it is a
// millisecond of 1970), and of one that starts after any window of a test.
constexpr qint64 BEFORE_THE_WINDOW = 1000;
constexpr qint64 AFTER_THE_WINDOW = 4'000'000'000'000;

const char* const PAGE = R"(
import QtQml
import Roost.Api

QtObject {
    property string directory: Roost.logs.directory
    property string roostLog: Roost.logs.roostLog
    property string roostdLog: Roost.logs.roostdLog
    property int warnings: Roost.logs.warnings
    property int errors: Roost.logs.errors
    function markSeen() { Roost.logs.markSeen() }
}
)";

QJsonObject Snapshot(qint64 since, int warnings, int errors) {
    return {{"since", since}, {"warnings", warnings}, {"errors", errors}};
}

QStringList Lines(const QString& path) {
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly)) {
        return {};
    }
    return QString::fromUtf8(file.readAll())
        .split(QLatin1Char('\n'), Qt::SkipEmptyParts);
}

bool Write(const QString& path, const QByteArray& content) {
    QFile file(path);
    return file.open(QIODevice::WriteOnly) && file.write(content) > 0;
}

}  // namespace

class LogsTest : public QObject {
    Q_OBJECT

private:
    // The real roostd, the Api over it that is not connected yet, and the
    // Logs under test that follows it, over a counter of its own that the
    // test moves (the window's handler is not involved).
    // The window is there first, then roostd starts: roostd's records are all
    // after the start of the window.
    bool Prepare() {
        MakeLogs();
        if (!StartRoostd()) {
            return false;
        }
        Logs_->attach(*Api_);
        return ConnectApi();
    }

    void MakeLogs() {
        Logs_ = std::make_unique<Logs>(QStringLiteral("/unused"), Counter(),
                                       FAST_POLL_MS);
    }

    // The real roostd, and the Api over it that is not connected yet.
    bool StartRoostd() {
        if (!Daemon_->IsValid() || !Daemon_->Start(ROOSTD_PATH)) {
            return false;
        }
        // Short retry delays: a restart of roostd under load must not push
        // the next attempt past the test's timeout.
        Api_ = std::make_unique<api::Api>(api::ApiOptions{
            .FirstReconnectDelay = std::chrono::milliseconds{20},
            .MaxReconnectDelay = std::chrono::milliseconds{80}});
        return true;
    }

    bool ConnectApi() {
        Api_->Connect(Daemon_->SocketPath());
        return QTest::qWaitFor([this] { return Api_->IsConnected(); },
                               TIMEOUT_MS);
    }

    // The counts that roostd gives now, by the method.
    QJsonObject RoostdCounts() {
        QFuture<rpc::Result> answer = Api_->Io().Request("logs.counts");
        if (!WaitFor(answer) || !answer.result()) {
            return {};
        }
        return answer.result()->toObject();
    }

    // A peer that breaks the framing: roostd logs a warning (one).
    void BreakAConnection() {
        QLocalSocket peer;
        peer.connectToServer(Daemon_->SocketPath());
        QVERIFY(peer.waitForConnected(TIMEOUT_MS));
        peer.write(OVERSIZED_FRAME);
        peer.flush();
        QTRY_COMPARE_WITH_TIMEOUT(peer.state(), QLocalSocket::UnconnectedState,
                                  TIMEOUT_MS);
    }

    // One more warning in roostd, and its count of them after that.
    bool WarnInRoostd(quint64* warnings) {
        const auto before =
            static_cast<quint64>(RoostdCounts().value("warnings").toDouble());
        BreakAConnection();
        return !QTest::currentTestFailed() &&
               QTest::qWaitFor(
                   [&] {
                       *warnings = static_cast<quint64>(
                           RoostdCounts().value("warnings").toDouble());
                       return *warnings > before;
                   },
                   TIMEOUT_MS);
    }

    // Waits for the Logs to show the first counts of roostd: one warning in
    // roostd that it then shows, and what roostd had before it.
    bool Synchronised() {
        quint64 warnings = 0;
        return WarnInRoostd(&warnings) &&
               QTest::qWaitFor(
                   [&] {
                       return static_cast<quint64>(Logs_->warnings()) ==
                              warnings;
                   },
                   TIMEOUT_MS);
    }

    bool RestartRoostd() {
        QSignalSpy lost(Api_.get(), &api::Api::Disconnected);
        if (!Daemon_->Stop() ||
            !(QTest::qWaitFor([&] { return !lost.isEmpty(); }, TIMEOUT_MS) ||
              !lost.isEmpty())) {
            return false;
        }
        return Daemon_->Start(ROOSTD_PATH) &&
               QTest::qWaitFor([this] { return Api_->IsConnected(); },
                               TIMEOUT_MS);
    }

    std::unique_ptr<testing::RoostdProcess> Daemon_;
    std::unique_ptr<api::Api> Api_;
    // New for each test: a counter only counts up.
    std::unique_ptr<LogCounter> CounterOwner_;
    LogCounter& Counter() { return *CounterOwner_; }
    std::unique_ptr<Logs> Logs_;

private slots:
    void initTestCase() { InstallLogMessagePattern(); }

    void init() {
        Daemon_ = std::make_unique<testing::RoostdProcess>();
        CounterOwner_ = std::make_unique<LogCounter>();
    }

    void cleanup() {
        UninstallLogHandler();
        // A test that failed before the plugin was unloaded.
        DropLogCategoryOfFiles(PluginLogCategory("demo"));
        Logs_.reset();
        Api_.reset();
        Daemon_.reset();
        CounterOwner_.reset();
    }

    void TheFilesAreInTheDirectoryOfTheSocket() {
        const QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const testing::ScopedEnv socket(
            "ROOST_SOCKET", dir.filePath("run/roostd.sock").toUtf8());
        QQmlEngine engine;
        QQmlComponent component(&engine);
        component.setData(PAGE, QUrl());
        const std::unique_ptr<QObject> page(component.create());
        QVERIFY2(page, qPrintable(component.errorString()));

        // The literal paths: the directory of the socket, and the names the
        // window writes and roostd is started with.
        const QString directory = dir.filePath("run");
        QCOMPARE(page->property("directory").toString(), directory);
        QCOMPARE(page->property("roostLog").toString(),
                 dir.filePath("run/roost.log"));
        QCOMPARE(page->property("roostdLog").toString(),
                 dir.filePath("run/roostd.log"));
    }

    // The window's own handler and nothing else (a window that has no
    // roostd): the records of the real handler, as QML reads the numbers.
    void TheWindowsOwnRecordsAreCountedAndMarkSeenTakesThemOff() {
        InstallLogCounting();
        const QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const testing::ScopedEnv socket("ROOST_SOCKET",
                                        dir.filePath("roostd.sock").toUtf8());
        QQmlEngine engine;
        QQmlComponent component(&engine);
        component.setData(PAGE, QUrl());
        const std::unique_ptr<QObject> page(component.create());
        QVERIFY2(page, qPrintable(component.errorString()));
        // The counter is the process's: what earlier tests logged is not ours.
        QVERIFY(QMetaObject::invokeMethod(page.get(), "markSeen"));
        QCOMPARE(page->property("warnings").toInt(), 0);

        QTest::ignoreMessage(QtWarningMsg, "one warning");
        qWarning("one warning");
        QTest::ignoreMessage(QtCriticalMsg, "one error");
        qCritical("one error");
        QTest::ignoreMessage(QtInfoMsg, "not counted");
        qInfo("not counted");

        QTRY_COMPARE_WITH_TIMEOUT(page->property("warnings").toInt(), 1,
                                  TIMEOUT_MS);
        QTRY_COMPARE_WITH_TIMEOUT(page->property("errors").toInt(), 1,
                                  TIMEOUT_MS);

        QVERIFY(QMetaObject::invokeMethod(page.get(), "markSeen"));
        QCOMPARE(page->property("warnings").toInt(), 0);
        QCOMPARE(page->property("errors").toInt(), 0);
        QTest::ignoreMessage(QtWarningMsg, "after");
        qWarning("after");
        QTRY_COMPARE_WITH_TIMEOUT(page->property("warnings").toInt(), 1,
                                  TIMEOUT_MS);
        QCOMPARE(page->property("errors").toInt(), 0);
    }

    // The thread of the message handler is not the GUI thread: the numbers
    // come to the GUI thread by the poll, and the signal is emitted there.
    void RecordsOfAnotherThreadComeToTheGuiThread() {
        Logs logs(QStringLiteral("/unused"), Counter(), FAST_POLL_MS);
        QThread* const gui = QThread::currentThread();
        bool inGuiThread = true;
        connect(&logs, &Logs::warningsChanged, &logs, [&] {
            inGuiThread = inGuiThread && QThread::currentThread() == gui;
        });

        std::thread writer([&] {
            for (int i = 0; i < 100; ++i) {
                Counter().Count(QtWarningMsg);
            }
            Counter().Count(QtCriticalMsg);
        });
        writer.join();

        QTRY_COMPARE_WITH_TIMEOUT(logs.warnings(), 100, TIMEOUT_MS);
        QTRY_COMPARE_WITH_TIMEOUT(logs.errors(), 1, TIMEOUT_MS);
        QVERIFY(inGuiThread);
    }

    void TheCountsAreTheWindowsPlusRoostds() {
        QVERIFY(Prepare());
        Counter().Count(QtWarningMsg);
        Counter().Count(QtWarningMsg);
        Counter().Count(QtCriticalMsg);
        Counter().Count(QtFatalMsg);
        QTRY_COMPARE_WITH_TIMEOUT(Logs_->warnings(), 2, TIMEOUT_MS);
        QTRY_COMPARE_WITH_TIMEOUT(Logs_->errors(), 2, TIMEOUT_MS);

        // The way roostd's counts come is the event, not a look at the method:
        // the method was asked once, when the connection came up.
        quint64 warnings = 0;
        QVERIFY(WarnInRoostd(&warnings));
        const quint64 errors =
            static_cast<quint64>(RoostdCounts().value("errors").toDouble());
        QTRY_COMPARE_WITH_TIMEOUT(static_cast<quint64>(Logs_->warnings()),
                                  2 + warnings, TIMEOUT_MS);
        QTRY_COMPARE_WITH_TIMEOUT(static_cast<quint64>(Logs_->errors()),
                                  2 + errors, TIMEOUT_MS);
    }

    void MarkSeenTakesOffTheCountsOfBothAndTheNextOnesCount() {
        QVERIFY(Prepare());
        QVERIFY(Synchronised());
        QVERIFY(Logs_->warnings() >= 1);
        Counter().Count(QtWarningMsg);
        Counter().Count(QtCriticalMsg);
        QTRY_VERIFY_WITH_TIMEOUT(Logs_->errors() >= 1, TIMEOUT_MS);

        Logs_->markSeen();
        QCOMPARE(Logs_->warnings(), 0);
        QCOMPARE(Logs_->errors(), 0);

        // A record of each kind after it.
        Counter().Count(QtWarningMsg);
        QTRY_COMPARE_WITH_TIMEOUT(Logs_->warnings(), 1, TIMEOUT_MS);
        BreakAConnection();
        QTRY_COMPARE_WITH_TIMEOUT(Logs_->warnings(), 2, TIMEOUT_MS);
        Counter().Count(QtCriticalMsg);
        QTRY_COMPARE_WITH_TIMEOUT(Logs_->errors(), 1, TIMEOUT_MS);
    }

    void ARoostdThatStartedAgainBeginsFromZeroAndTheOldBaseDoesNotApply() {
        QVERIFY(Prepare());
        QVERIFY(Synchronised());
        BreakAConnection();
        BreakAConnection();
        QTRY_VERIFY_WITH_TIMEOUT(Logs_->warnings() >= 3, TIMEOUT_MS);
        // Seen: the base is what the old roostd has counted, more than the new
        // one will have.
        Logs_->markSeen();
        QCOMPARE(Logs_->warnings(), 0);

        QVERIFY(RestartRoostd());
        const QJsonObject fresh = RoostdCounts();
        const auto start = static_cast<qint64>(fresh.value("since").toDouble());
        QVERIFY(start > 1'000'000'000'000);
        const auto counted =
            static_cast<qint64>(fresh.value("warnings").toDouble());
        // Everything the new roostd has counted is unseen.
        QTRY_COMPARE_WITH_TIMEOUT(Logs_->warnings(), counted, TIMEOUT_MS);
        quint64 warnings = 0;
        QVERIFY(WarnInRoostd(&warnings));
        QTRY_COMPARE_WITH_TIMEOUT(static_cast<quint64>(Logs_->warnings()),
                                  warnings, TIMEOUT_MS);
        QCOMPARE(static_cast<qint64>(warnings), counted + 1);
    }

    void WithoutRoostdTheLastNumbersStay() {
        QVERIFY(Prepare());
        QVERIFY(Synchronised());
        const qint64 known = Logs_->warnings();
        QVERIFY(known >= 1);

        QSignalSpy lost(Api_.get(), &api::Api::Disconnected);
        QVERIFY(Daemon_->Stop());
        QTRY_VERIFY_WITH_TIMEOUT(!lost.isEmpty(), TIMEOUT_MS);
        // A look at the numbers after the loss: the window's own record is
        // shown, so the poll has run since, and roostd's part is still there.
        Counter().Count(QtWarningMsg);
        QTRY_COMPARE_WITH_TIMEOUT(Logs_->warnings(), known + 1, TIMEOUT_MS);
        QTRY_COMPARE_WITH_TIMEOUT(Logs_->errors(), 0, TIMEOUT_MS);
    }

    void ASnapshotThatIsBelowWhatIsKnownOfTheSameStartIsOlder() {
        Logs logs(QStringLiteral("/unused"), Counter(), FAST_POLL_MS);
        logs.follow(Snapshot(AFTER_THE_WINDOW, 3, 1));
        QCOMPARE(logs.warnings(), 3);
        QCOMPARE(logs.errors(), 1);
        // The event that came after the answer that was asked later.
        logs.follow(Snapshot(AFTER_THE_WINDOW, 2, 0));
        QCOMPARE(logs.warnings(), 3);
        QCOMPARE(logs.errors(), 1);
        logs.follow(Snapshot(AFTER_THE_WINDOW, 4, 1));
        QCOMPARE(logs.warnings(), 4);
        // Another start: its counts are its own, and the unseen ones of the
        // old start (4 and 1) stay.
        logs.follow(Snapshot(AFTER_THE_WINDOW + 1, 1, 0));
        QCOMPARE(logs.warnings(), 5);
        QCOMPARE(logs.errors(), 1);
    }

    void ASnapshotThatIsNotCountsIsIgnored() {
        Logs logs(QStringLiteral("/unused"), Counter(), FAST_POLL_MS);
        logs.follow(Snapshot(AFTER_THE_WINDOW, 3, 1));
        logs.follow({});
        logs.follow({{"since", "5"}, {"warnings", 9}, {"errors", 9}});
        logs.follow(
            {{"since", AFTER_THE_WINDOW}, {"warnings", -1}, {"errors", 9}});
        logs.follow(
            {{"since", AFTER_THE_WINDOW}, {"warnings", 1.5}, {"errors", 9}});
        logs.follow({{"since", AFTER_THE_WINDOW}, {"warnings", 9}});
        QCOMPARE(logs.warnings(), 3);
        QCOMPARE(logs.errors(), 1);
    }

    void TheBaseOfAnOldStartDoesNotApplyToTheNewOne() {
        Logs logs(QStringLiteral("/unused"), Counter(), FAST_POLL_MS);
        logs.follow(Snapshot(AFTER_THE_WINDOW, 10, 2));
        logs.markSeen();
        QCOMPARE(logs.warnings(), 0);
        logs.follow(Snapshot(AFTER_THE_WINDOW, 11, 2));
        QCOMPARE(logs.warnings(), 1);
        // A roostd that started again, with fewer than the base: its 4 and 1
        // and the one record of the old that was not seen.
        logs.follow(Snapshot(AFTER_THE_WINDOW + 1, 4, 1));
        QCOMPARE(logs.warnings(), 5);
        QCOMPARE(logs.errors(), 1);
        logs.markSeen();
        QCOMPARE(logs.warnings(), 0);
        QCOMPARE(logs.errors(), 0);
        logs.follow(Snapshot(AFTER_THE_WINDOW + 1, 6, 1));
        QCOMPARE(logs.warnings(), 2);
    }

    // What the old roostd had unseen stays across any number of starts, for
    // warnings and errors both, until markSeen.
    void TheUnseenOfAnOldStartStaysUntilMarkSeen() {
        Logs logs(QStringLiteral("/unused"), Counter(), FAST_POLL_MS);
        logs.follow(Snapshot(AFTER_THE_WINDOW, 3, 2));
        logs.follow(Snapshot(AFTER_THE_WINDOW + 1, 1, 1));
        QCOMPARE(logs.warnings(), 4);
        QCOMPARE(logs.errors(), 3);
        logs.follow(Snapshot(AFTER_THE_WINDOW + 2, 0, 0));
        QCOMPARE(logs.warnings(), 4);
        QCOMPARE(logs.errors(), 3);
        logs.markSeen();
        QCOMPARE(logs.warnings(), 0);
        QCOMPARE(logs.errors(), 0);
        logs.follow(Snapshot(AFTER_THE_WINDOW + 2, 2, 1));
        QCOMPARE(logs.warnings(), 2);
        QCOMPARE(logs.errors(), 1);
    }

    // A roostd that was running before the window: what it had is not
    // counted, what comes after is.
    void ARoostdThatStartedBeforeTheWindowIsCountedFromItsFirstSnapshot() {
        Logs logs(QStringLiteral("/unused"), Counter(), FAST_POLL_MS);
        logs.follow(Snapshot(BEFORE_THE_WINDOW, 10, 2));
        QCOMPARE(logs.warnings(), 0);
        QCOMPARE(logs.errors(), 0);
        logs.follow(Snapshot(BEFORE_THE_WINDOW, 12, 2));
        QCOMPARE(logs.warnings(), 2);
        QCOMPARE(logs.errors(), 0);
        // The same roostd asked again: the base stays the first one.
        logs.follow(Snapshot(BEFORE_THE_WINDOW, 12, 3));
        QCOMPARE(logs.errors(), 1);
        // One that starts after the window counts from zero, whatever the
        // base of the old one was.
        logs.follow(Snapshot(AFTER_THE_WINDOW, 1, 0));
        QCOMPARE(logs.warnings(), 3);
    }

    // A roostd that started after the window but before the last markSeen
    // (the panel showed its lines while the window was reconnecting): what it
    // had at its first answer is seen, what comes after is counted.
    void
    ARoostdThatStartedBeforeTheLastMarkSeenIsCountedFromItsFirstSnapshot() {
        Logs logs(QStringLiteral("/unused"), Counter(), FAST_POLL_MS);
        const qint64 started = QDateTime::currentMSecsSinceEpoch();
        // markSeen in a later millisecond than the start of that roostd.
        QTRY_VERIFY_WITH_TIMEOUT(QDateTime::currentMSecsSinceEpoch() > started,
                                 TIMEOUT_MS);
        logs.markSeen();
        logs.follow(Snapshot(started, 5, 1));
        QCOMPARE(logs.warnings(), 0);
        QCOMPARE(logs.errors(), 0);
        logs.follow(Snapshot(started, 6, 1));
        QCOMPARE(logs.warnings(), 1);
        QCOMPARE(logs.errors(), 0);
    }

    // The real roostd, which has warnings before the window's Logs exists:
    // they are not counted, and what it logs after is.
    void ARoostdThatWasRunningBeforeTheWindowIsCountedFromTheWindow() {
        QVERIFY(StartRoostd() && ConnectApi());
        quint64 before = 0;
        QVERIFY(WarnInRoostd(&before));
        QVERIFY(WarnInRoostd(&before));
        QVERIFY(before >= 2);

        MakeLogs();
        Logs_->attach(*Api_);
        quint64 after = 0;
        QVERIFY(WarnInRoostd(&after));
        QCOMPARE(after, before + 1);
        // Only the one after, not what was there at the first answer.
        QTRY_COMPARE_WITH_TIMEOUT(Logs_->warnings(), 1, TIMEOUT_MS);
    }

    // The window is there first, roostd starts after it and has warnings
    // before the window asks: all of them are counted.
    void ARoostdThatStartedAfterTheWindowIsCountedFromItsStart() {
        MakeLogs();
        QVERIFY(StartRoostd() && ConnectApi());
        quint64 total = 0;
        QVERIFY(WarnInRoostd(&total));
        QVERIFY(WarnInRoostd(&total));
        QCOMPARE(Logs_->warnings(), 0);

        Logs_->attach(*Api_);
        QTRY_COMPARE_WITH_TIMEOUT(static_cast<quint64>(Logs_->warnings()),
                                  total, TIMEOUT_MS);
    }

    // roostd goes and another starts, nobody has looked: the numbers do not
    // drop to the new one's.
    void TheUnseenOfARoostdThatWentIsKeptWhenAnotherStarts() {
        QVERIFY(Prepare());
        QVERIFY(Synchronised());
        quint64 old = 0;
        QVERIFY(WarnInRoostd(&old));
        QTRY_COMPARE_WITH_TIMEOUT(static_cast<quint64>(Logs_->warnings()), old,
                                  TIMEOUT_MS);

        QVERIFY(RestartRoostd());
        const auto counted =
            static_cast<quint64>(RoostdCounts().value("warnings").toDouble());
        QTRY_COMPARE_WITH_TIMEOUT(static_cast<quint64>(Logs_->warnings()),
                                  old + counted, TIMEOUT_MS);
        quint64 now = 0;
        QVERIFY(WarnInRoostd(&now));
        QTRY_COMPARE_WITH_TIMEOUT(static_cast<quint64>(Logs_->warnings()),
                                  old + now, TIMEOUT_MS);

        Logs_->markSeen();
        QCOMPARE(Logs_->warnings(), 0);
        QVERIFY(WarnInRoostd(&now));
        QTRY_COMPARE_WITH_TIMEOUT(Logs_->warnings(), 1, TIMEOUT_MS);
    }

    void AQmlFileOfAPluginLogsUnderTheCategoryOfThePlugin() {
        const QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString logPath = dir.filePath("window.log");
        auto sink = LogSink::Open(logPath);
        QVERIFY(sink.has_value());
        InstallLogHandler(std::move(*sink), LogPassOn::No);

        const QString plugin = dir.filePath("plugins/demo");
        const QString other = dir.filePath("elsewhere");
        QVERIFY(QDir().mkpath(plugin));
        QVERIFY(QDir().mkpath(other));
        const QString source = QStringLiteral(
            "import QtQml\n"
            "QtObject { Component.onCompleted: console.warn(\"said %1\") }\n");
        QVERIFY(
            Write(plugin + "/Said.qml", source.arg("by the plugin").toUtf8()));
        QVERIFY(Write(other + "/Said.qml", source.arg("elsewhere").toUtf8()));

        QQmlEngine engine;
        auto* const roost =
            engine.singletonInstance<RoostSingleton*>("Roost.Api", "Roost");
        QVERIFY(roost != nullptr);
        roost->addPluginDirectory("demo", plugin);

        const auto say = [&](const QString& directory) {
            QQmlComponent component(
                &engine, QUrl::fromLocalFile(directory + "/Said.qml"));
            const std::unique_ptr<QObject> object(component.create());
            QVERIFY2(object, qPrintable(component.errorString()));
        };
        say(plugin);
        say(other);

        const auto lineOf = [&](const QString& text) {
            for (const QString& line : Lines(logPath)) {
                if (line.endsWith(text)) {
                    return line;
                }
            }
            return QString();
        };
        const QString mine = lineOf("said by the plugin");
        QVERIFY2(QRegularExpression(
                     QStringLiteral(R"( W roost\.plugin\.demo: said by the )"
                                    R"(plugin$)"))
                     .match(mine)
                     .hasMatch(),
                 qPrintable(mine));
        // A file that is not in the plugin's directory keeps Qt's category.
        const QString theirs = lineOf("said elsewhere");
        QVERIFY2(!theirs.isEmpty() && !theirs.contains("roost.plugin."),
                 qPrintable(theirs));

        // Unloaded: its files are nobody's again.
        roost->dropPluginDirectory("demo");
        say(plugin);
        const QStringList said = Lines(logPath).filter("said by the plugin");
        QCOMPARE(said.size(), 2);
        QVERIFY2(said[0].contains(" roost.plugin.demo: "), qPrintable(said[0]));
        QVERIFY2(!said[1].contains("roost.plugin."), qPrintable(said[1]));
    }
};

QTEST_MAIN(LogsTest)
#include "logs_test.moc"
