// The benchmark that fixes the encoding of SDK 0.x (05-plugins.md, "Загрузка и
// рукопожатие"; 14-open-questions.md): what the GUI thread pays, in CPU time,
// for a round trip of host->call, and for an event, when the data is JSON text.
//
// Everything is the real code. The methods are registered with
// Dispatcher::Register and answer prepared results with rpc::Ready, so no
// socket and no roostd are involved: what is measured is the window's side of
// the call. The events are said with BusService::Emit, the one that a window
// event takes (the names are under `window.`): the routing of a bus.event of
// roostd ends in the same listener, and what comes before it is not the GUI
// thread's.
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
// and 1000 measured ones; the table has the median and the 95th percentile.
//
// Budgets (09-budgets.md: 4 ms of GUI-thread work per frame, a quarter of it
// for the SDK): p95 of path (a) is within 20 us for an event of ~200 B, 0.1 ms
// for a result of sessions.list with 50 rows, 1 ms for 500 rows, and is not
// above the p95 of path (c) for the same data. The budgets are a property of
// the optimized build: an unoptimized build and ROOST_SDK_BENCH=report (a
// shared CI runner, slower and noisy) print the numbers and do not check them.

#include <QCoreApplication>
#include <QEventLoop>
#include <QJSEngine>
#include <QJSValue>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonValue>
#include <QObject>
#include <QQmlComponent>
#include <QQmlEngine>
#include <QQmlExtensionPlugin>
#include <QString>
#include <QTest>
#include <QTimer>
#include <QtGlobal>
#include <QtLogging>

#include <algorithm>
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
#include "core/rpc.hpp"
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

constexpr int WARMUP_TRIPS = 100;
constexpr int MEASURED_TRIPS = 1000;
constexpr int TRIPS = WARMUP_TRIPS + MEASURED_TRIPS;
constexpr int WAIT_MS = 120000;

// The budgets of p95, in us.
constexpr double EVENT_BUDGET_US = 20;
constexpr double LIST_50_BUDGET_US = 100;
constexpr double LIST_500_BUDGET_US = 1000;
constexpr double NO_BUDGET_US = 1e9;

const char* const PLUGIN_ID = "sdk_bench";

const QString QML = QStringLiteral(R"(
import QtQml
import Roost.Api

QtObject {
    id: root
    property var owner: QtObject {}
    property string method
    property int warmup
    property int total
    property int done

    function subscribeEvent() {
        return Roost.bus.subscribe("window.bench.qml", owner,
            function (name, payload) { probe.EndEvent() })
    }
    function start(name, warmupTrips, measuredTrips) {
        method = name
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
        Roost.call(method, undefined, function (error, result) {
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

bool ReportMode() {
#ifndef NDEBUG
    return true;
#else
    return qEnvironmentVariable("ROOST_SDK_BENCH") == "report";
#endif
}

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
            const QJsonValue value = result;
            if (!dispatch.Register(name, [this, value](const rpc::Call&) {
                    ++Served_;
                    return rpc::Ready(Prepared(value));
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

    // Path (a) and (b): the plugin calls `method` itself.
    bool PluginCalls(const char* method, bool parse, Stats& stats) {
        Report_.reset();
        const int servedBefore = Served_;
        if (!Api_->Bus().Emit("window.bench.start",
                              QJsonObject{{"method", method},
                                          {"parse", parse},
                                          {"warmup", WARMUP_TRIPS},
                                          {"count", MEASURED_TRIPS}}) ||
            !WaitForReport()) {
            return false;
        }
        const std::vector<std::int64_t> samples =
            Numbers(Report_->value("samples").toArray());
        if (samples.size() != MEASURED_TRIPS ||
            Served_ - servedBefore != TRIPS) {
            return false;
        }
        stats = StatsOf(samples);
        return true;
    }

    // Path (c): Roost.call from QML.
    bool QmlCalls(const char* method, Stats& stats) {
        Probe_.Samples.clear();
        Probe_.Finished = false;
        const int servedBefore = Served_;
        Invoke("start", {QJSValue(QString::fromLatin1(method)),
                         QJSValue(WARMUP_TRIPS), QJSValue(MEASURED_TRIPS)});
        if (!Wait([this] { return Probe_.Finished; }) ||
            Probe_.Samples.size() != MEASURED_TRIPS ||
            Served_ - servedBefore != TRIPS) {
            return false;
        }
        stats = StatsOf(Probe_.Samples);
        return true;
    }

    // The CPU time from before an event is said to the end of its listener,
    // for the listeners that note the end themselves.
    template <class TEnds>
    bool EventTrips(const char* name, TEnds&& endsOf, Stats& stats) {
        std::vector<std::int64_t> starts;
        starts.reserve(TRIPS);
        const QJsonObject payload = StateChanged();
        for (int i = 0; i < TRIPS; ++i) {
            const std::int64_t start = ThreadCpuNs();
            if (!Api_->Bus().Emit(name, payload)) {
                return false;
            }
            starts.push_back(start);
            // A listener that is queued is let to run before the next trip.
            QCoreApplication::processEvents();
        }
        const std::vector<std::int64_t> ends = endsOf();
        if (ends.size() != static_cast<std::size_t>(TRIPS)) {
            return false;
        }
        std::vector<std::int64_t> trips;
        for (std::size_t i = WARMUP_TRIPS; i < ends.size(); ++i) {
            trips.push_back(ends[i] - starts[i]);
        }
        stats = StatsOf(trips);
        return true;
    }

    bool PluginEvents(const char* name, Stats& stats) {
        return EventTrips(
            name,
            [this] {
                Report_.reset();
                if (!Api_->Bus().Emit("window.bench.report", QJsonValue()) ||
                    !WaitForReport()) {
                    return std::vector<std::int64_t>();
                }
                return Numbers(Report_->value("ends").toArray());
            },
            stats);
    }

    bool QmlEvents(Stats& stats) {
        Probe_.Ends.clear();
        return EventTrips(
            "window.bench.qml", [this] { return Probe_.Ends; }, stats);
    }

    static void Print(const char* what, const char* path, const Stats& stats) {
        qInfo("sdk call bench [%s] %s: p50 %.2f us, p95 %.2f us", what, path,
              stats.P50, stats.P95);
    }

    // The checks of one payload: the budget of path (a) and the baseline.
    static void Judge(const char* what, const Stats& parsed, const Stats& qml,
                      double budgetUs) {
        if (ReportMode()) {
            qInfo(
                "sdk call bench [%s]: report mode or an unoptimized build, "
                "p95 of (a) %.2f us against %.0f us and (c) %.2f us is not "
                "checked",
                what, parsed.P95, budgetUs, qml.P95);
            return;
        }
        QVERIFY2(parsed.P95 <= budgetUs,
                 qPrintable(QString("%1: p95 %2 us of the SDK path is over "
                                    "the budget of %3 us")
                                .arg(what)
                                .arg(parsed.P95)
                                .arg(budgetUs)));
        QVERIFY2(parsed.P95 <= qml.P95,
                 qPrintable(QString("%1: p95 %2 us of the SDK path is above "
                                    "%3 us of Roost.call")
                                .arg(what)
                                .arg(parsed.P95)
                                .arg(qml.P95)));
    }

    void MeasureCall(const char* what, const char* method, double budgetUs) {
        Stats parsed;
        Stats raw;
        Stats qml;
        QVERIFY(PluginCalls(method, true, parsed));
        QVERIFY(PluginCalls(method, false, raw));
        QVERIFY(QmlCalls(method, qml));
        Print(what, "(a) host->call, parsed by the plugin", parsed);
        Print(what, "(b) host->call, not parsed", raw);
        Print(what, "(c) Roost.call from QML", qml);
        Judge(what, parsed, qml, budgetUs);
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

private slots:
    void initTestCase() { QVERIFY(Prepare()); }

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
        Stats parsed;
        Stats raw;
        Stats qml;
        QVERIFY(PluginEvents("window.bench.parse", parsed));
        QVERIFY(PluginEvents("window.bench.raw", raw));
        QVERIFY(QmlEvents(qml));
        Print("event", "(a) subscribe, parsed by the plugin", parsed);
        Print("event", "(b) subscribe, not parsed", raw);
        Print("event", "(c) Roost.bus.subscribe from QML", qml);
        Judge("event", parsed, qml, EVENT_BUDGET_US);
    }

    void ACallOfSmallResult() {
        // No budget in the issue for a call of a small result: the numbers
        // only.
        MeasureCall("small result", "bench.event", NO_BUDGET_US);
    }

    void SessionsListOf50Rows() {
        MeasureCall("sessions.list 50 rows", "bench.sessions50",
                    LIST_50_BUDGET_US);
    }

    void SessionsListOf500Rows() {
        MeasureCall("sessions.list 500 rows", "bench.sessions500",
                    LIST_500_BUDGET_US);
    }

    // No budget in the issue for the document: the numbers only.
    void AStoreDocumentOf64Kilobytes() {
        MeasureCall("store document 64 KB", "bench.store64k", NO_BUDGET_US);
    }
};

QTEST_MAIN(SdkCallBenchTest)
#include "sdk_call_bench_test.moc"
