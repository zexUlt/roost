// logs.counts: the method and the event of roostd
// (roostd/log_counts_service.hpp). The service alone, over a Server in this
// process, with a counter that the test moves and an interval of tens of
// milliseconds, for the coalescing and the silence; and the real roostd as a
// process, whose own warnings are counted. Temporary directories only.

#include <QDateTime>
#include <QFile>
#include <QFileInfo>
#include <QJsonObject>
#include <QLocalSocket>
#include <QRegularExpression>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QTest>

#include <memory>

#include "core/rpc_client.hpp"
#include "helpers/roostd_process.hpp"
#include "roostd/log_counts_service.hpp"
#include "roostd/server.hpp"

using namespace roost;

namespace {

constexpr int TIMEOUT_MS = 10000;
// The service in this process looks at the counts this often.
constexpr int FAST_INTERVAL_MS = 30;

// The bytes of a frame that is longer than any frame may be: roostd closes the
// connection and logs a warning.
const QByteArray OVERSIZED_FRAME("\x7f\xff\xff\xff\0", 5);

}  // namespace

class LogCountsServiceTest : public QObject {
    Q_OBJECT

private:
    bool Connect(const QString& socketPath) {
        Client_ = std::make_unique<RpcClient>();
        QFuture<rpc::Result> hello = Client_->Connect(socketPath);
        if (!QTest::qWaitFor([&] { return hello.isFinished(); }, TIMEOUT_MS) ||
            !hello.result()) {
            return false;
        }
        Events_ = std::make_unique<QSignalSpy>(
            Client_.get(), &RpcClient::NotificationReceived);
        return Call("bus.subscribe", {{"pattern", "logs.*"}}).has_value();
    }

    rpc::Result Call(const QString& method, const QJsonObject& params = {}) {
        QFuture<rpc::Result> future = Client_->Request(method, params);
        if (!QTest::qWaitFor([&] { return future.isFinished(); }, TIMEOUT_MS)) {
            return std::unexpected(rpc::Error{.Message = "timed out"});
        }
        return future.result();
    }

    QJsonObject Counts() {
        const rpc::Result answer = Call("logs.counts");
        if (!answer) {
            qWarning().noquote() << "logs.counts:" << answer.error().Message;
            return {};
        }
        return answer->toObject();
    }

    static QJsonObject Expected(qint64 since, int warnings, int errors) {
        return {{"since", since}, {"warnings", warnings}, {"errors", errors}};
    }

    // The payloads of the logs.counts events so far.
    QList<QJsonObject> Published() const {
        QList<QJsonObject> events;
        for (const QList<QVariant>& notification : *Events_) {
            const QJsonObject event =
                notification[1].value<QJsonValue>().toObject();
            if (notification[0] == "bus.event" &&
                event.value("name") == "logs.counts") {
                events.append(event.value("payload").toObject());
            }
        }
        return events;
    }

    // Waits for the service to have looked at the counts `rounds` more times.
    static bool LookedAgain(QSignalSpy& checked, int rounds) {
        const qsizetype target = checked.count() + rounds;
        return QTest::qWaitFor([&] { return checked.count() >= target; },
                               TIMEOUT_MS);
    }

    // A warning for the real roostd to log: a peer that breaks the framing.
    void BreakAConnection(const QString& socketPath) {
        QLocalSocket peer;
        peer.connectToServer(socketPath);
        QVERIFY(peer.waitForConnected(TIMEOUT_MS));
        peer.write(OVERSIZED_FRAME);
        peer.flush();
        // roostd closes it, and logs that.
        QTRY_COMPARE_WITH_TIMEOUT(peer.state(), QLocalSocket::UnconnectedState,
                                  TIMEOUT_MS);
    }

    static int LinesOfLevel(const QString& path, const QString& level) {
        QFile file(path);
        if (!file.open(QIODevice::ReadOnly)) {
            return -1;
        }
        const QRegularExpression pattern(QStringLiteral(" pid=\\d+ ") + level +
                                         QLatin1Char(' '));
        int lines = 0;
        for (const QByteArray& line : file.readAll().split('\n')) {
            lines += pattern.match(QString::fromUtf8(line)).hasMatch();
        }
        return lines;
    }

    // The service alone.
    std::unique_ptr<QTemporaryDir> Dir_;
    std::unique_ptr<Server> Server_;
    // New for each test: a counter only counts up.
    std::unique_ptr<LogCounter> CounterOwner_;
    std::unique_ptr<LogCountsService> Service_;
    std::unique_ptr<QSignalSpy> Checked_;

    std::unique_ptr<testing::RoostdProcess> Daemon_;
    std::unique_ptr<RpcClient> Client_;
    std::unique_ptr<QSignalSpy> Events_;

    bool StartService(qint64 since) {
        Dir_ = std::make_unique<QTemporaryDir>();
        Server_ = std::make_unique<Server>();
        if (!Dir_->isValid() ||
            !Server_->Listen(Dir_->filePath("roostd.sock"))) {
            return false;
        }
        Service_ = std::make_unique<LogCountsService>(*Server_, Counter(),
                                                      since, FAST_INTERVAL_MS);
        Checked_ = std::make_unique<QSignalSpy>(Service_.get(),
                                                &LogCountsService::Checked);
        return Connect(Dir_->filePath("roostd.sock"));
    }

    LogCounter& Counter() { return *CounterOwner_; }

private slots:
    void init() { CounterOwner_ = std::make_unique<LogCounter>(); }

    void cleanup() {
        Checked_.reset();
        Events_.reset();
        Client_.reset();
        Service_.reset();
        Server_.reset();
        Daemon_.reset();
        CounterOwner_.reset();
    }

    void TheMethodAnswersSinceAndTheCounts() {
        Counter().Count(QtWarningMsg);
        Counter().Count(QtCriticalMsg);
        QVERIFY(StartService(1700000000123));

        QCOMPARE(Counts(), Expected(1700000000123, 1, 1));
    }

    void WarningsAndErrorsAreCountedAsTheLogCounterDoes() {
        QVERIFY(StartService(1));
        Counter().Count(QtWarningMsg);
        Counter().Count(QtDebugMsg);
        Counter().Count(QtInfoMsg);
        Counter().Count(QtFatalMsg);

        QCOMPARE(Counts(), Expected(1, 1, 1));
    }

    void AWarningAndAnErrorComeAsAnEventWithTheNewNumbers() {
        QVERIFY(StartService(7));

        Counter().Count(QtWarningMsg);
        Counter().Count(QtCriticalMsg);

        QTRY_COMPARE_WITH_TIMEOUT(Published().size(), 1, TIMEOUT_MS);
        QCOMPARE(Published().first(), Expected(7, 1, 1));
    }

    void ManyRecordsInARoundAreOneEvent() {
        QVERIFY(StartService(7));
        // The service looks at the counts from this event loop, so no round
        // comes in between.
        for (int i = 0; i < 200; ++i) {
            Counter().Count(QtWarningMsg);
        }
        for (int i = 0; i < 3; ++i) {
            Counter().Count(QtCriticalMsg);
        }

        QTRY_COMPARE_WITH_TIMEOUT(Published().size(), 1, TIMEOUT_MS);
        // Rounds that follow, and an answer that comes after every event they
        // could have made (one connection keeps the order).
        QVERIFY(LookedAgain(*Checked_, 3));
        QCOMPARE(Counts(), Expected(7, 200, 3));
        const QList<QJsonObject> events = Published();
        QCOMPARE(events.size(), 1);
        QCOMPARE(events.first(), Expected(7, 200, 3));
    }

    void NoEventWithoutAChange() {
        Counter().Count(QtWarningMsg);
        QVERIFY(StartService(7));

        // What was counted before the service began is not news.
        QVERIFY(LookedAgain(*Checked_, 3));
        QCOMPARE(Counts(), Expected(7, 1, 0));
        QVERIFY(Published().isEmpty());

        Counter().Count(QtWarningMsg);
        QTRY_COMPARE_WITH_TIMEOUT(Published().size(), 1, TIMEOUT_MS);
        // A debug record changes nothing, and neither does the next round.
        Counter().Count(QtDebugMsg);
        QVERIFY(LookedAgain(*Checked_, 3));
        QCOMPARE(Counts(), Expected(7, 2, 0));
        QCOMPARE(Published().size(), 1);
    }

    void EachChangeIsItsOwnEvent() {
        QVERIFY(StartService(7));
        Counter().Count(QtWarningMsg);
        QTRY_COMPARE_WITH_TIMEOUT(Published().size(), 1, TIMEOUT_MS);
        Counter().Count(QtCriticalMsg);
        QTRY_COMPARE_WITH_TIMEOUT(Published().size(), 2, TIMEOUT_MS);

        QCOMPARE(Published().last(), Expected(7, 1, 1));
    }

    // The real roostd, with and without --log: its own warning is counted,
    // comes as an event, and the next run says it is another run.
    void TheRealRoostdCountsItsOwnWarnings_data() {
        QTest::addColumn<bool>("withLog");
        QTest::newRow("--log") << true;
        QTest::newRow("no --log") << false;
    }

    void TheRealRoostdCountsItsOwnWarnings() {
        QFETCH(bool, withLog);
        Daemon_ = std::make_unique<testing::RoostdProcess>();
        QVERIFY(Daemon_->IsValid());
        const QString log =
            QFileInfo(Daemon_->SocketPath()).absolutePath() + "/roostd.log";
        const QStringList arguments =
            withLog ? QStringList{"--log", log} : QStringList{};
        QVERIFY(Daemon_->Start(ROOSTD_PATH, arguments));
        QVERIFY(Connect(Daemon_->SocketPath()));

        const QJsonObject before = Counts();
        QVERIFY(before.value("since").toDouble() > 1.0e12);
        QCOMPARE(before.value("errors").toInt(), 0);
        const int warnings = before.value("warnings").toInt();
        // What it logged on the way up came before the first look: no event.

        BreakAConnection(Daemon_->SocketPath());

        QTRY_COMPARE_WITH_TIMEOUT(Published().size(), 1, TIMEOUT_MS);
        const QJsonObject event = Published().first();
        QCOMPARE(event,
                 Expected(before.value("since").toInteger(), warnings + 1, 0));
        QCOMPARE(Counts(), event);
        if (withLog) {
            // Every counted warning is a line of the file, and the other way.
            QTRY_COMPARE_WITH_TIMEOUT(LinesOfLevel(log, "W"), warnings + 1,
                                      TIMEOUT_MS);
            QCOMPARE(LinesOfLevel(log, "C"), 0);
        }

        // Another run: another since, and the count begins again.
        Client_.reset();
        Events_.reset();
        QVERIFY(Daemon_->Stop());
        QVERIFY(Daemon_->Start(ROOSTD_PATH, arguments));
        QVERIFY(Connect(Daemon_->SocketPath()));
        const QJsonObject after = Counts();
        QVERIFY(after.value("since").toDouble() >
                before.value("since").toDouble());
        QCOMPARE(after.value("warnings").toInt(), warnings);
    }
};

QTEST_MAIN(LogCountsServiceTest)
#include "log_counts_service_test.moc"
