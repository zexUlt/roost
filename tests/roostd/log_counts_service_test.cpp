// logs.counts: the method and the event of roostd
// (roostd/log_counts_service.hpp). The service alone, over a Server in this
// process, with a counter that the test moves and an interval of tens of
// milliseconds, for the coalescing and the silence; and the real roostd as a
// process, whose own warnings are counted. The service is driven by the
// records (no poll), so the tests wait for an event, or for the answer that
// follows the events that could have come. Temporary directories only.

#include <QCoreApplication>
#include <QDateTime>
#include <QFile>
#include <QFileInfo>
#include <QJsonObject>
#include <QLocalSocket>
#include <QRegularExpression>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QTest>
#include <QTimer>

#include <atomic>
#include <memory>
#include <thread>
#include <vector>

#include "core/rpc_client.hpp"
#include "helpers/roostd_process.hpp"
#include "roostd/log_counts_service.hpp"
#include "roostd/server.hpp"

using namespace roost;

namespace {

constexpr int TIMEOUT_MS = 10000;
// The service in this process looks at the counts this often.
constexpr int FAST_INTERVAL_MS = 30;
// For the case that reads "no event yet" inside the interval: long enough that
// a slow machine does not end it before the test has looked.
constexpr int SLOW_INTERVAL_MS = 3000;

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

    // An answer that comes after every event the service published before it
    // (one connection keeps the order), and with the counts it has now.
    QJsonObject Barrier() { return Counts(); }

    // Runs the calls that the thread of a record queued for the service, so
    // that the service has been woken (and its timer runs) before the test
    // goes on. The records of a test come from this thread.
    void LetTheServiceHearTheRecords() {
        QCoreApplication::sendPostedEvents(Service_.get(), QEvent::MetaCall);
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

    bool StartService(qint64 since, int intervalMs = FAST_INTERVAL_MS) {
        Dir_ = std::make_unique<QTemporaryDir>();
        Server_ = std::make_unique<Server>();
        if (!Dir_->isValid() ||
            !Server_->Listen(Dir_->filePath("roostd.sock"))) {
            return false;
        }
        Service_ = std::make_unique<LogCountsService>(*Server_, Counter(),
                                                      since, intervalMs);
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
        // Nothing else was counted, so no round follows: the answer is the
        // barrier for an event that a second round could have made.
        QCOMPARE(Barrier(), Expected(7, 200, 3));
        const QList<QJsonObject> events = Published();
        QCOMPARE(events.size(), 1);
        QCOMPARE(events.first(), Expected(7, 200, 3));
        QCOMPARE(Checked_->count(), 1);
    }

    // The event is not made at once: the first record starts an interval, and
    // the records inside it join the event at its end. "Not yet" is read with
    // no turn of the event loop since the records (the interval cannot end,
    // nor an event arrive, in between), so it does not depend on how long the
    // rest takes.
    void RecordsInsideTheIntervalAreOneEventAtItsEnd() {
        QVERIFY(StartService(7, SLOW_INTERVAL_MS));
        const QTimer* const timer = Service_->findChild<QTimer*>();
        if (timer == nullptr) {
            QFAIL("the service has no timer");
        }
        QVERIFY(!timer->isActive());

        Counter().Count(QtWarningMsg);
        LetTheServiceHearTheRecords();
        // The service has heard it and runs its interval, with no look yet.
        QVERIFY(timer->isActive());
        QVERIFY(Published().isEmpty());
        QCOMPARE(Checked_->count(), 0);

        Counter().Count(QtCriticalMsg);
        LetTheServiceHearTheRecords();
        QVERIFY(timer->isActive());
        QVERIFY(Published().isEmpty());
        QCOMPARE(Checked_->count(), 0);

        QTRY_COMPARE_WITH_TIMEOUT(Published().size(), 1, TIMEOUT_MS);
        QCOMPARE(Published().first(), Expected(7, 1, 1));
        QCOMPARE(Barrier(), Expected(7, 1, 1));
        QCOMPARE(Published().size(), 1);
    }

    void NoEventWithoutAChange() {
        Counter().Count(QtWarningMsg);
        QVERIFY(StartService(7));

        // What was counted before the service began is not news.
        QCOMPARE(Barrier(), Expected(7, 1, 0));
        QVERIFY(Published().isEmpty());
        QCOMPARE(Checked_->count(), 0);

        Counter().Count(QtWarningMsg);
        QTRY_COMPARE_WITH_TIMEOUT(Published().size(), 1, TIMEOUT_MS);
        // A debug record changes nothing: it does not even wake the service.
        Counter().Count(QtDebugMsg);
        Counter().Count(QtInfoMsg);
        LetTheServiceHearTheRecords();
        QCOMPARE(Barrier(), Expected(7, 2, 0));
        QCOMPARE(Published().size(), 1);
        QCOMPARE(Checked_->count(), 1);
    }

    // The point of the hook: with no record, roostd does not wake. What wakes
    // the service is its timer, so the state to read is that the timer is not
    // running (a poll would run it at once), right after the start and after
    // a round trip through the service.
    void AnIdleServiceDoesNotWake() {
        QVERIFY(StartService(7));
        const QTimer* const timer = Service_->findChild<QTimer*>();
        if (timer == nullptr) {
            QFAIL("the service has no timer");
        }
        QVERIFY(!timer->isActive());

        QCOMPARE(Barrier(), Expected(7, 0, 0));

        QVERIFY(!timer->isActive());
        QCOMPARE(Checked_->count(), 0);
        QVERIFY(Published().isEmpty());
    }

    // RemoveObserver returns only after the call that is inside the observer
    // has left it, so the observer may be destroyed after it. The observer
    // here is held inside the call until the test lets it go. The barrier is
    // ObserverWaits: it moves only once the taker is in the wait for the call,
    // and from then on a right RemoveObserver cannot return before the test
    // lets the call go. One that does not wait never moves it, and the test
    // fails at the timeout.
    void TakingTheObserverBackWaitsForTheCallInsideIt() {
        struct Holding final : LogCountObserver {
            void CountsChanged() noexcept override {
                Calls.fetch_add(1);
                // Only the first call is held.
                if (Held.exchange(true)) {
                    return;
                }
                while (!Let.load()) {
                    std::this_thread::yield();
                }
            }
            std::atomic<int> Calls{0};
            std::atomic<bool> Held{false};
            std::atomic<bool> Let{false};
        } observer;
        std::atomic<bool> taken{false};
        LogCounter& counter = Counter();
        counter.SetObserver(&observer);

        std::thread logger([&] { counter.Count(QtWarningMsg); });
        const bool inside =
            QTest::qWaitFor([&] { return observer.Held.load(); }, TIMEOUT_MS);
        std::thread taker;
        bool waiting = false;
        bool takenBack = false;
        bool returnedEarly = false;
        if (inside) {
            const quint64 waits = counter.ObserverWaits();
            taker = std::thread([&] {
                counter.RemoveObserver(&observer);
                taken.store(true);
            });
            // The taker is in the wait for the call inside.
            waiting = QTest::qWaitFor(
                [&] { return counter.ObserverWaits() > waits; }, TIMEOUT_MS);
            // The observer is no longer told once the taker has cleared the
            // slot: a record that does not call it shows that.
            takenBack = QTest::qWaitFor(
                [&] {
                    const int calls = observer.Calls.load();
                    counter.Count(QtWarningMsg);
                    return observer.Calls.load() == calls;
                },
                TIMEOUT_MS);
            returnedEarly = taken.load();
        }
        observer.Let.store(true);
        logger.join();
        if (taker.joinable()) {
            taker.join();
        }

        QVERIFY(inside);
        QVERIFY(waiting);
        QVERIFY(takenBack);
        QVERIFY2(!returnedEarly, "RemoveObserver returned inside the call");
        QVERIFY(taken.load());
    }

    // An observer that another one has replaced does not clear the slot of
    // the new one when it goes.
    void AnObserverThatWasReplacedDoesNotTakeTheSlotOfTheOne() {
        struct Counting final : LogCountObserver {
            void CountsChanged() noexcept override { Calls.fetch_add(1); }
            std::atomic<int> Calls{0};
        } first, second;
        LogCounter& counter = Counter();
        counter.SetObserver(&first);
        QTest::ignoreMessage(
            QtWarningMsg, "LogCounter: an observer is replaced by another one");
        counter.SetObserver(&second);

        counter.RemoveObserver(&first);
        counter.Count(QtWarningMsg);
        QCOMPARE(second.Calls.load(), 1);
        QCOMPARE(first.Calls.load(), 0);

        counter.RemoveObserver(&second);
        counter.Count(QtWarningMsg);
        QCOMPARE(second.Calls.load(), 1);
    }

    // The flag is cleared by the look, not by the wake-up: a stream of records
    // that does not stop still gets its event at the end of the first
    // interval. If the wake-up cleared it, each record would start the
    // interval anew and no event would come while the stream lasts.
    void AnEventComesWhileTheRecordsDoNotStop() {
        QVERIFY(StartService(7));

        std::atomic<bool> stop{false};
        std::thread writer([&] {
            while (!stop.load()) {
                Counter().Count(QtWarningMsg);
                std::this_thread::yield();
            }
        });
        const bool event =
            QTest::qWaitFor([&] { return !Published().isEmpty(); }, TIMEOUT_MS);
        stop.store(true);
        writer.join();

        QVERIFY2(event, "no event while the records go on");
    }

    // The thread that logs is not the thread of the service: the records of
    // four of them, at once, are told through the one queued call, and the
    // last event has the total.
    void RecordsOfThreadsComeAsEventsWithTheTotal() {
        QVERIFY(StartService(7));

        constexpr int threads = 4;
        constexpr int records = 250;
        std::vector<std::thread> writers;
        for (int writer = 0; writer < threads; ++writer) {
            writers.emplace_back([this] {
                for (int i = 0; i < records; ++i) {
                    Counter().Count(QtWarningMsg);
                    Counter().Count(QtCriticalMsg);
                }
            });
        }
        for (std::thread& writer : writers) {
            writer.join();
        }

        const QJsonObject total =
            Expected(7, threads * records, threads * records);
        QTRY_VERIFY_WITH_TIMEOUT(
            !Published().isEmpty() && Published().last() == total, TIMEOUT_MS);
        // Events only grow, and the barrier shows none after the total.
        QCOMPARE(Barrier(), total);
        const QList<QJsonObject> events = Published();
        QVERIFY(!events.isEmpty());
        QCOMPARE(events.last(), total);
        for (qsizetype i = 1; i < events.size(); ++i) {
            QVERIFY(events[i].value("warnings").toInt() >=
                    events[i - 1].value("warnings").toInt());
            QVERIFY(events[i].value("errors").toInt() >=
                    events[i - 1].value("errors").toInt());
        }
    }

    // A service that is gone is no longer told: the counter goes on counting.
    void AGoneServiceIsNotTold() {
        QVERIFY(StartService(7));
        Client_.reset();
        Events_.reset();
        Checked_.reset();
        Service_.reset();

        Counter().Count(QtWarningMsg);
        QCOMPARE(Counter().Warnings(), quint64{1});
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
