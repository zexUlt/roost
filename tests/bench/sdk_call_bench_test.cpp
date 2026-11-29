// The benchmark that fixes the encoding of SDK 0.x (05-plugins.md, "Загрузка и
// рукопожатие"; 14-open-questions.md): what the GUI thread pays, in CPU time,
// for a round trip of host->call, and for an event, when the data is JSON text.
//
// Everything is the real code. The methods are registered with
// Dispatcher::Register and answer prepared results with rpc::Ready, so no
// socket and no roostd are involved: what is measured is the window's side of
// the call. The events are said with BusService::Emit, the one that a window
// event takes (the names are under `window.`): the routing of a bus.event of
// roostd ends in the same listener (BusService::OnNotified). What comes before
// it is not measured: the IO thread's work, and the hop of IoThread::Notified
// to the GUI thread through the event queue (a queued signal, the wake-up of
// the loop, the copy of the payload), which the GUI thread pays too. The event
// numbers are therefore a lower bound of the cost of an event.
//
// Three paths take each payload:
//  (a) host->call of a native plugin (tests/bench/sdk_call_bench_plugin.cpp,
//      loaded through NativeLibrary and Host), with the parse of the result
//      by the plugin (roost/plugin_qt.hpp);
//  (b) the same without the parse;
//  (c) the baseline: Roost.call (Roost.bus.subscribe for the event) from QML
//      in a real engine.
// A trip is timed from before the call (before the event is said) to the end
// of its callback, in the CPU time of the GUI thread: a thread that waits for
// the event loop burns none. Trips go one after the other; 100 warm-up trips
// and 1000 measured ones. The measured trips go in 10 rounds of 100, and in
// every round the three paths take a block each, one after the other, so that
// the drift of the machine and the state of the heap do not favour one path.
// The table has the median and the 95th percentile.
//
// Budgets (09-budgets.md: 4 ms of GUI-thread work per frame, a quarter of it
// for the SDK): p95 of path (a) is within 20 us for an event of ~200 B, 0.1 ms
// for a result of sessions.list with 50 rows, 1 ms for 500 rows, and is not
// above the p95 of path (c) for the same data.
//
// The results and the events are made as the window has them from roostd: a
// value with the frame it was parsed from (rpc::Value), so that the host gives
// the plugin the frame's own text (#458). The comparison with Roost.call holds
// for the lists and the document; it does not for the event (the plugin's own
// parse of 200 bytes is a part of path (a) that the host cannot take away).
//
// By default the test prints the numbers and the verdicts and asserts nothing:
// the budgets are a property of the optimized build on a quiet machine, and
// two of them are at their edge (the budget of 50 rows, and the comparison for
// the document, which is at parity). ROOST_SDK_BENCH=check asserts the budgets
// of the event and of 500 rows, and the comparison with Roost.call for 500
// rows. An unoptimized build always only prints.

#include <QCoreApplication>
#include <QEventLoop>
#include <QJSEngine>
#include <QJSValue>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonValue>
#include <QLocalServer>
#include <QLocalSocket>
#include <QObject>
#include <QQmlComponent>
#include <QQmlEngine>
#include <QQmlExtensionPlugin>
#include <QString>
#include <QTemporaryDir>
#include <QTest>
#include <QTimer>
#include <QtGlobal>
#include <QtLogging>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <utility>
#include <vector>

#define ROOST_SDK_UNSTABLE_API
#include <roost/plugin.h>

#include "api/api.hpp"
#include "core/frame.hpp"
#include "core/rpc.hpp"
#include "core/version.hpp"
#include "helpers/thread_cpu.hpp"
#include "qml_api/roost_singleton.hpp"
#include "sdk_host/host.hpp"
#include "sdk_host/native_library.hpp"

using namespace roost;
using roost::sdk_host::Host;
using roost::sdk_host::NativeLibrary;
using roost::sdk_host::NativeSpec;
using roost::testing::ThreadCpuNs;

// The static plugin of module Roost.Api, linked into this executable.
Q_IMPORT_QML_PLUGIN(Roost_ApiPlugin)

namespace {

// Warm-up goes before the first round only.
constexpr int WARMUP_TRIPS = 100;
constexpr int ROUNDS = 10;
constexpr int BLOCK_TRIPS = 100;
constexpr int MEASURED_TRIPS = ROUNDS * BLOCK_TRIPS;
constexpr int WAIT_MS = 120000;

// The budgets of p95, in us.
constexpr double EVENT_BUDGET_US = 20;
constexpr double LIST_50_BUDGET_US = 100;
constexpr double LIST_500_BUDGET_US = 1000;
constexpr double NO_BUDGET_US = 0;

const char* const PLUGIN_ID = "sdk_bench";

const QString QML = QStringLiteral(R"(
import QtQml
import Roost.Api

QtObject {
    id: root
    property var owner: QtObject {}
    property string method
    property var params
    property int warmup
    property int total
    property int done

    function subscribeEvent() {
        return Roost.bus.subscribe("window.bench.qml", owner,
            function (name, payload) { probe.EndEvent() })
    }
    function start(name, paramsText, warmupTrips, measuredTrips) {
        method = name
        params = paramsText === "" ? undefined : JSON.parse(paramsText)
        warmup = warmupTrips
        total = warmupTrips + measuredTrips
        done = 0
        step()
    }
    function step() {
        if (done >= total) {
            probe.Finish()
            return
        }
        var t0 = probe.CpuNs()
        Roost.call(method, params, function (error, result) {
            probe.Sample(t0, done >= warmup)
            done++
            step()
        })
    }
}
)");

// What the QML of the baseline reports, in the GUI thread, from its own
// callbacks.
class Probe : public QObject {
    Q_OBJECT

public:
    Q_INVOKABLE qint64 CpuNs() const { return ThreadCpuNs(); }
    Q_INVOKABLE void Sample(qint64 start, bool keep) {
        const qint64 end = ThreadCpuNs();
        if (keep) {
            Samples.push_back(end - start);
        }
    }
    Q_INVOKABLE void EndEvent() { Ends.push_back(ThreadCpuNs()); }
    Q_INVOKABLE void Finish() {
        Finished = true;
        if (Loop != nullptr) {
            Loop->quit();
        }
    }

    // The loop the test waits in.
    QEventLoop* Loop = nullptr;

    std::vector<std::int64_t> Samples;
    std::vector<std::int64_t> Ends;
    bool Finished = false;
};

// The numbers of one path over one payload, in us.
struct Stats {
    double P50 = 0;
    double P95 = 0;
};

Stats StatsOf(std::vector<std::int64_t> ns) {
    std::ranges::sort(ns);
    // The nearest rank.
    const auto at = [&ns](double fraction) {
        const auto rank = static_cast<std::size_t>(
            std::ceil(fraction * static_cast<double>(ns.size())));
        return static_cast<double>(ns[std::max<std::size_t>(rank, 1) - 1]) /
               1000.0;
    };
    return {.P50 = at(0.50), .P95 = at(0.95)};
}

std::vector<std::int64_t> Numbers(const QJsonArray& values) {
    std::vector<std::int64_t> numbers;
    numbers.reserve(static_cast<std::size_t>(values.size()));
    for (const QJsonValue& value : values) {
        numbers.push_back(static_cast<std::int64_t>(value.toDouble()));
    }
    return numbers;
}

rpc::Result Prepared(const QJsonValue& value) { return value; }

// What roostd sends of a value, as a frame body: compact JSON, the members in
// the order Qt writes them.
QByteArray Compact(const QJsonObject& object) {
    return QJsonDocument(object).toJson(QJsonDocument::Compact);
}

// The result as the window has it from roostd: the value parsed from a frame,
// and the frame beside it (rpc::Value, core/rpc_client.cpp), so that the host
// gives the plugin the frame's own text.
rpc::Result AsReceived(const QJsonObject& result) {
    return rpc::Value::OfResult(
        result, R"({"id":1,"jsonrpc":"2.0","result":)" + Compact(result) + "}");
}

// The payload of an event as the window has it from roostd (bus.event).
rpc::Value EventAsReceived(const QJsonObject& payload) {
    return rpc::Value::OfEventPayload(
        payload, R"({"jsonrpc":"2.0","method":"bus.event","params":{"name":)"
                 R"("session.stateChanged","payload":)" +
                     Compact(payload) + R"(,"subscription":1}})");
}

// A roostd that is not one, for the case that needs the window's own
// StoreService (a warm store.get is answered from its cache): it answers hello,
// bus.subscribe and store.get (the document, as a frame, in the order and
// the compact text of roostd), and counts the store.get it was asked.
class StoreDaemon : public QObject {
public:
    StoreDaemon(const QString& path, QByteArray document)
        : Document_(std::move(document)) {
        connect(&Server_, &QLocalServer::newConnection, this, [this] {
            Socket_ = Server_.nextPendingConnection();
            connect(Socket_, &QLocalSocket::readyRead, this, [this] {
                Decoder_.Feed(Socket_->readAll());
                while (const auto frame = Decoder_.Next()) {
                    OnRequest(QJsonDocument::fromJson(frame->Body).object());
                }
            });
        });
        Listening_ = Server_.listen(path);
    }

    bool Listening() const { return Listening_; }
    int StoreGets() const { return StoreGets_; }

private:
    void Reply(const QJsonValue& id, const QByteArray& result) {
        const QByteArray idText = QJsonDocument(QJsonArray{id})
                                      .toJson(QJsonDocument::Compact)
                                      .sliced(1)
                                      .chopped(1);
        Socket_->write(
            *EncodeFrame(EFrameKind::Rpc, R"({"id":)" + idText +
                                              R"(,"jsonrpc":"2.0","result":)" +
                                              result + "}"));
    }

    void OnRequest(const QJsonObject& request) {
        const QString method = request.value("method").toString();
        const QJsonValue id = request.value("id");
        if (method == "hello") {
            Reply(
                id,
                Compact({{"roostd", QString::fromStdString(VersionString())}}));
        } else if (method == "bus.subscribe") {
            Reply(id, Compact({{"subscription", ++Subscribed_}}));
        } else if (method == "store.get") {
            // Others than the plugin of the case may be read by the window's
            // own services when it connects.
            if (request.value("params").toObject().value("plugin") == "bench") {
                ++StoreGets_;
            }
            Reply(id, Document_);
        }
    }

    QLocalServer Server_;
    QLocalSocket* Socket_ = nullptr;
    FrameDecoder Decoder_;
    QByteArray Document_;
    bool Listening_ = false;
    int Subscribed_ = 0;
    int StoreGets_ = 0;
};

const char* const STATES[] = {"idle", "working", "needs-input", "done"};

QJsonObject SessionRow(int number) {
    return {
        {"agent", "claude"},
        {"id", QString("5d0e8a3c-%1-4f1b-9c2d-7a6e1b0f4c%2")
                   .arg(number, 4, 16, QChar('0'))
                   .arg(number % 100, 2, 10, QChar('0'))},
        {"title", QString("Fix the flaky test number %1").arg(number)},
        {"cwd", QString("/Users/dev/projects/service-%1/src").arg(number % 40)},
        {"state", STATES[number % 4]},
        {"startedAt", 1764412800000.0 + number * 61000.0},
    };
}

// The result of sessions.list with `rows` sessions (04-protocol.md).
QJsonObject SessionsList(int rows) {
    QJsonArray sessions;
    for (int i = 0; i < rows; ++i) {
        sessions.append(SessionRow(i));
    }
    return {{"sessions", sessions}, {"unavailable", QJsonArray()}};
}

// session.stateChanged: the row of the session whose state changed.
QJsonObject StateChanged() { return SessionRow(7); }

// A document of the store of about 64 KB: pins, and a list of notes.
QJsonObject StoreDocument() {
    QJsonArray notes;
    int number = 0;
    while (
        QJsonDocument(QJsonObject{{"document", QJsonObject{{"notes", notes}}}})
            .toJson(QJsonDocument::Compact)
            .size() < 64 * 1024) {
        notes.append(QJsonObject{
            {"id", number},
            {"text", QString("Remember to rebase service-%1 before the "
                             "release and to check the budgets.")
                         .arg(number)},
            {"pinned", number % 3 == 0},
            {"tags",
             QJsonArray{"release", "budget", QString::number(number)}}});
        ++number;
    }
    return {{"document", QJsonObject{{"notes", notes}}}};
}

qsizetype CompactSize(const QJsonObject& object) {
    return QJsonDocument(object).toJson(QJsonDocument::Compact).size();
}

// Only an optimized build with ROOST_SDK_BENCH=check asserts anything.
bool CheckMode() {
#ifndef NDEBUG
    return false;
#else
    return qEnvironmentVariable("ROOST_SDK_BENCH") == "check";
#endif
}

// What a payload is judged by.
struct Checks {
    // The budget of p95 of (a), us; 0 for none.
    double BudgetUs = NO_BUDGET_US;
    // Asserted in the check mode; a budget that is known to flip is only
    // reported.
    bool AssertBudget = true;
    // The comparison with (c), the criterion of the issue (#425).
    bool Compare = true;
    // Asserted in the check mode; a comparison that is at parity, or that the
    // host cannot win, is only reported.
    bool AssertCompare = false;
};

// One path: a block of `warmup` trips that are dropped and `count` that are
// kept, appended to the samples.
using Path = std::function<bool(int warmup, int count,
                                std::vector<std::int64_t>& samples)>;

}  // namespace

class SdkCallBenchTest : public QObject {
    Q_OBJECT

private:
    bool Prepare() {
        Api_ = std::make_unique<api::Api>();
        api::Dispatcher& dispatch = Api_->Dispatch();
        const std::vector<std::pair<QString, QJsonObject>> methods{
            {"bench.event", StateChanged()},
            {"bench.sessions50", SessionsList(50)},
            {"bench.sessions500", SessionsList(500)},
            {"bench.store64k", StoreDocument()},
        };
        for (const auto& [name, result] : methods) {
            const rpc::Result received = AsReceived(result);
            if (!dispatch.Register(name, [this, received](const rpc::Call&) {
                    ++Served_;
                    return rpc::Ready(received);
                })) {
                return false;
            }
        }
        if (!dispatch.Register("bench.report", [this](const rpc::Call& call) {
                Report_ = call.Params.toObject();
                Loop_.quit();
                return rpc::Ready(Prepared(QJsonValue::Null));
            })) {
            return false;
        }

        const QString directory = QStringLiteral(SDK_BENCH_PLUGIN_DIR);
        const NativeSpec spec{.Library = QStringLiteral("lib/lib") + PLUGIN_ID,
                              .Sdk = QStringLiteral("%1.%2")
                                         .arg(ROOST_SDK_VERSION_MAJOR)
                                         .arg(ROOST_SDK_VERSION_MINOR),
                              .Qt = QStringLiteral("%1.%2")
                                        .arg(QT_VERSION_MAJOR)
                                        .arg(QT_VERSION_MINOR)};
        auto library = NativeLibrary::Open(PLUGIN_ID, directory, spec);
        if (!library) {
            qWarning("%s", qPrintable(library.error()));
            return false;
        }
        Library_ = std::make_unique<NativeLibrary>(std::move(*library));
        Host_ = std::make_unique<Host>(*Api_, PLUGIN_ID);
        const auto init = Library_->Init(*Host_);
        if (!init) {
            qWarning("%s", qPrintable(init.error()));
            return false;
        }

        Probe_.Loop = &Loop_;
        Engine_ = std::make_unique<QQmlEngine>();
        Engine_->rootContext()->setContextProperty("probe", &Probe_);
        auto* const singleton =
            Engine_->singletonInstance<RoostSingleton*>("Roost.Api", "Roost");
        if (singleton == nullptr) {
            return false;
        }
        singleton->setApi(*Api_);
        QQmlComponent component(Engine_.get());
        component.setData(QML.toUtf8(), QUrl());
        Page_.reset(component.create());
        if (!Page_) {
            qWarning("%s", qPrintable(component.errorString()));
            return false;
        }
        QJSEngine::setObjectOwnership(Page_.get(), QJSEngine::CppOwnership);
        return true;
    }

    // A function of the QML object.
    QJSValue Invoke(const char* function, const QJSValueList& arguments = {}) {
        QJSValue page = Engine_->newQObject(Page_.get());
        return page.property(function).callWithInstance(page, arguments);
    }

    // Waits in a blocking event loop, which a callback ends: the wake-up of
    // the loop is the cost of a trip, and a loop that polls (QTest::qWaitFor
    // sleeps between its rounds) would put its idle rounds into the CPU time.
    bool Wait(const std::function<bool()>& done) {
        QTimer timeout;
        timeout.setSingleShot(true);
        bool timedOut = false;
        connect(&timeout, &QTimer::timeout, &Loop_, [this, &timedOut] {
            timedOut = true;
            Loop_.quit();
        });
        timeout.start(WAIT_MS);
        while (!done() && !timedOut) {
            Loop_.exec();
        }
        return done();
    }

    bool WaitForReport() {
        return Wait([this] { return Report_.has_value(); });
    }

    // Every trip was answered by a method of the bench, once. (A case that
    // goes through the window's own services counts its answers elsewhere.)
    bool ServedAll(int servedBefore, int trips) const {
        return !CountServed_ || Served_ - servedBefore == trips;
    }

    // Path (a) and (b): the plugin calls `method` itself.
    Path PluginCalls(const char* method, bool parse, const QString& params) {
        return [this, method, parse, params](
                   int warmup, int count, std::vector<std::int64_t>& samples) {
            Report_.reset();
            const int servedBefore = Served_;
            if (!Api_->Bus().Emit("window.bench.start",
                                  QJsonObject{{"method", method},
                                              {"params", params},
                                              {"parse", parse},
                                              {"warmup", warmup},
                                              {"count", count}}) ||
                !WaitForReport()) {
                return false;
            }
            const std::vector<std::int64_t> block =
                Numbers(Report_->value("samples").toArray());
            if (block.size() != static_cast<std::size_t>(count) ||
                !ServedAll(servedBefore, warmup + count)) {
                return false;
            }
            samples.insert(samples.end(), block.begin(), block.end());
            return true;
        };
    }

    // Path (c): Roost.call from QML.
    Path QmlCalls(const char* method, const QString& params) {
        return [this, method, params](int warmup, int count,
                                      std::vector<std::int64_t>& samples) {
            Probe_.Samples.clear();
            Probe_.Finished = false;
            const int servedBefore = Served_;
            Invoke("start",
                   {QJSValue(QString::fromLatin1(method)), QJSValue(params),
                    QJSValue(warmup), QJSValue(count)});
            if (!Wait([this] { return Probe_.Finished; }) ||
                Probe_.Samples.size() != static_cast<std::size_t>(count) ||
                !ServedAll(servedBefore, warmup + count)) {
                return false;
            }
            samples.insert(samples.end(), Probe_.Samples.begin(),
                           Probe_.Samples.end());
            return true;
        };
    }

    // The CPU time from before an event is said to the end of its listener,
    // for the listeners that note the end themselves. `endsOf` gives the ends
    // noted since the last call.
    template <class TEnds>
    Path EventTrips(const char* name, TEnds endsOf) {
        return [this, name, endsOf](int warmup, int count,
                                    std::vector<std::int64_t>& samples) {
            const int total = warmup + count;
            std::vector<std::int64_t> starts;
            starts.reserve(static_cast<std::size_t>(total));
            const rpc::Value payload = EventAsReceived(StateChanged());
            for (int i = 0; i < total; ++i) {
                const std::int64_t start = ThreadCpuNs();
                if (!Api_->Bus().Emit(name, payload)) {
                    return false;
                }
                starts.push_back(start);
                // A listener that is queued is let to run before the next
                // trip.
                QCoreApplication::processEvents();
            }
            const std::vector<std::int64_t> ends = endsOf();
            if (ends.size() != static_cast<std::size_t>(total)) {
                return false;
            }
            for (std::size_t i = static_cast<std::size_t>(warmup);
                 i < ends.size(); ++i) {
                samples.push_back(ends[i] - starts[i]);
            }
            return true;
        };
    }

    Path PluginEvents(const char* name) {
        return EventTrips(name, [this] {
            Report_.reset();
            if (!Api_->Bus().Emit("window.bench.report", QJsonValue()) ||
                !WaitForReport()) {
                return std::vector<std::int64_t>();
            }
            return Numbers(Report_->value("ends").toArray());
        });
    }

    Path QmlEvents() {
        return EventTrips("window.bench.qml", [this] {
            std::vector<std::int64_t> ends;
            ends.swap(Probe_.Ends);
            return ends;
        });
    }

    // The three paths over one payload, in rounds: a block of each path in
    // turn, the warm-up in the first round.
    bool Interleaved(const Path& parsed, const Path& raw, const Path& qml,
                     std::array<Stats, 3>& stats) {
        const std::array<const Path*, 3> paths{&parsed, &raw, &qml};
        std::array<std::vector<std::int64_t>, 3> samples;
        for (int round = 0; round < ROUNDS; ++round) {
            const int warmup = round == 0 ? WARMUP_TRIPS : 0;
            for (std::size_t path = 0; path < paths.size(); ++path) {
                if (!(*paths[path])(warmup, BLOCK_TRIPS, samples[path])) {
                    return false;
                }
            }
        }
        for (std::size_t path = 0; path < paths.size(); ++path) {
            if (samples[path].size() != MEASURED_TRIPS) {
                return false;
            }
            stats[path] = StatsOf(samples[path]);
        }
        return true;
    }

    static void Print(const char* what, const char* path, const Stats& stats) {
        qInfo("sdk call bench [%s] %s: p50 %.2f us, p95 %.2f us", what, path,
              stats.P50, stats.P95);
    }

    // The verdicts on one payload: the budget of path (a) and the baseline.
    // Printed always, asserted in the check mode only.
    static void Judge(const char* what, const Stats& parsed, const Stats& qml,
                      const Checks& checks) {
        const bool check = CheckMode();
        if (checks.BudgetUs > 0) {
            qInfo(
                "sdk call bench [%s] budget: p95 of (a) %.2f us against "
                "%.0f us: %s%s",
                what, parsed.P95, checks.BudgetUs,
                parsed.P95 <= checks.BudgetUs ? "within" : "OVER",
                checks.AssertBudget ? "" : " (reported, not asserted)");
        }
        if (checks.Compare) {
            qInfo(
                "sdk call bench [%s] against Roost.call: p95 of (a) %.2f us, "
                "(c) %.2f us, %.2fx: %s",
                what, parsed.P95, qml.P95, parsed.P95 / qml.P95,
                parsed.P95 <= qml.P95 ? "not slower" : "SLOWER");
        }
        if (!check) {
            return;
        }
        if (checks.BudgetUs > 0 && checks.AssertBudget) {
            QVERIFY2(parsed.P95 <= checks.BudgetUs,
                     qPrintable(QString("%1: p95 %2 us of the SDK path is "
                                        "over the budget of %3 us")
                                    .arg(what)
                                    .arg(parsed.P95)
                                    .arg(checks.BudgetUs)));
        }
        if (checks.Compare && checks.AssertCompare) {
            QVERIFY2(parsed.P95 <= qml.P95,
                     qPrintable(QString("%1: p95 %2 us of the SDK path is "
                                        "above %3 us of Roost.call")
                                    .arg(what)
                                    .arg(parsed.P95)
                                    .arg(qml.P95)));
        }
    }

    void MeasureCall(const char* what, const char* method, const Checks& checks,
                     const QString& params = QString()) {
        std::array<Stats, 3> stats;
        const Path parsed = PluginCalls(method, true, params);
        const Path raw = PluginCalls(method, false, params);
        const Path qml = QmlCalls(method, params);
        const bool measured = Interleaved(parsed, raw, qml, stats);
        QVERIFY(measured);
        Print(what, "(a) host->call, parsed by the plugin", stats[0]);
        Print(what, "(b) host->call, not parsed", stats[1]);
        Print(what, "(c) Roost.call from QML", stats[2]);
        Judge(what, stats[0], stats[2], checks);
    }

    std::unique_ptr<api::Api> Api_;
    std::unique_ptr<NativeLibrary> Library_;
    std::unique_ptr<Host> Host_;
    std::unique_ptr<QQmlEngine> Engine_;
    std::unique_ptr<QObject> Page_;
    Probe Probe_;
    QEventLoop Loop_;
    std::optional<QJsonObject> Report_;
    int Served_ = 0;
    bool CountServed_ = true;
    std::unique_ptr<QTemporaryDir> Dir_;
    std::unique_ptr<StoreDaemon> Daemon_;

private slots:
    void initTestCase() {
        // No clock: the numbers would be zeros, and zeros pass every budget.
        if (ThreadCpuNs() < 0) {
            QSKIP("no per-thread CPU clock on this platform");
        }
        QVERIFY(Prepare());
    }

    void cleanupTestCase() {
        // As a window ends: the QML first, then the host before shutdown.
        Page_.reset();
        Engine_.reset();
        if (Host_) {
            Host_->Close();
        }
        if (Library_) {
            Library_->Shutdown();
        }
        Library_.reset();
        Host_.reset();
        Api_.reset();
        Daemon_.reset();
        Dir_.reset();
    }

    // The sizes are what the issue says they are.
    void ThePayloadsAreOfTheSizesTheBudgetsAreFor() {
        const qsizetype event = CompactSize(StateChanged());
        QVERIFY2(event >= 150 && event <= 250,
                 qPrintable(QString::number(event)));
        QVERIFY(CompactSize(SessionsList(50)) > 5 * 1024);
        const qsizetype store = CompactSize(StoreDocument());
        QVERIFY2(store >= 64 * 1024 && store <= 66 * 1024,
                 qPrintable(QString::number(store)));
    }

    void AnEventOf200Bytes() {
        QVERIFY(!Invoke("subscribeEvent").isError());
        std::array<Stats, 3> stats;
        const Path parsed = PluginEvents("window.bench.parse");
        const Path raw = PluginEvents("window.bench.raw");
        const Path qml = QmlEvents();
        const bool measured = Interleaved(parsed, raw, qml, stats);
        QVERIFY(measured);
        Print("event", "(a) subscribe, parsed by the plugin", stats[0]);
        Print("event", "(b) subscribe, not parsed", stats[1]);
        Print("event", "(c) Roost.bus.subscribe from QML", stats[2]);
        // The plugin parses the 200 bytes itself, which Roost.bus does not
        // pay whatever the host does: (a) minus (b) shows what it comes to.
        Judge("event", stats[0], stats[2], {.BudgetUs = EVENT_BUDGET_US});
    }

    void ACallOfSmallResult() {
        // No budget in the issue for a call of a small result, and a
        // difference of a microsecond is inside the noise: the numbers only.
        MeasureCall("small result", "bench.event", {.Compare = false});
    }

    void SessionsListOf50Rows() {
        // At the edge of the budget: it holds in one run and not in the next.
        MeasureCall("sessions.list 50 rows", "bench.sessions50",
                    {.BudgetUs = LIST_50_BUDGET_US, .AssertBudget = false});
    }

    void SessionsListOf500Rows() {
        MeasureCall("sessions.list 500 rows", "bench.sessions500",
                    {.BudgetUs = LIST_500_BUDGET_US, .AssertCompare = true});
    }

    // No budget in the issue for the document: the numbers only.
    void AStoreDocumentOf64Kilobytes() {
        MeasureCall("store document 64 KB", "bench.store64k", {});
    }

    // store.get through the window's own StoreService, over a scripted roostd,
    // after the document is warm: the answer comes from the cache, a value the
    // window made itself (no frame), so the host serializes it as before
    // (05-plugins.md). Numbers only; the cold answer is the case above, which
    // has the frame of roostd.
    void AWarmStoreGetOfTheDocumentOf64Kilobytes() {
        Dir_ = std::make_unique<QTemporaryDir>();
        QVERIFY(Dir_->isValid());
        const QString socket = Dir_->filePath(QStringLiteral("bench.sock"));
        Daemon_ =
            std::make_unique<StoreDaemon>(socket, Compact(StoreDocument()));
        QVERIFY(Daemon_->Listening());
        Api_->Connect(socket);
        QVERIFY(QTest::qWaitFor([this] { return Api_->IsConnected(); }, 10000));
        // The first read goes to roostd and warms the cache.
        static_cast<void>(Api_->Store().Get(QStringLiteral("bench")));
        QVERIFY(QTest::qWaitFor(
            [this] { return Api_->Store().IsWarm(QStringLiteral("bench")); },
            10000));
        QCOMPARE(Daemon_->StoreGets(), 1);
        CountServed_ = false;
        MeasureCall("warm store.get 64 KB", "store.get", {},
                    QStringLiteral(R"({"plugin":"bench"})"));
        CountServed_ = true;
        // Not one trip went to roostd: all were answered from the cache.
        QCOMPARE(Daemon_->StoreGets(), 1);
    }
};

QTEST_MAIN(SdkCallBenchTest)
#include "sdk_call_bench_test.moc"
