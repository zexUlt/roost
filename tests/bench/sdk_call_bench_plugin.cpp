// The plugin of sdk_call_bench_test: a native library on the C++ wrapper
// (sdk/include/roost/plugin.hpp) that measures what a plugin pays in the GUI
// thread for a round trip through host->call and for an event, with and
// without parsing the payload (roost/plugin_qt.hpp, QJsonDocument). The test
// drives it with events of the window (window.bench.*) and reads the numbers
// from its one call, bench.report.
//
//   window.bench.start   {method, params?, parse, warmup, count}: `warmup +
//                        count` calls of `method` with `params` (JSON text),
//                        one after the other (the next goes out from the
//                        callback of the last), each timed from before
//                        Host::Call to the end of its callback, with the parse
//                        of the result when `parse` is set.
//   window.bench.parse   an event to parse: the clock is read at the end of
//   window.bench.raw     its callback, and the test pairs it with its own read
//                        before it said the event (one clock for both: the
//                        CPU time of the GUI thread). `raw` does not parse.
//   window.bench.report  the clock reads of the events so far go to
//                        bench.report as {kind: "events", ends}.
//
// The results of a run of calls go to bench.report as {kind: "calls",
// samples}, in ns.

#include <roost/plugin.hpp>
#include <roost/plugin_qt.hpp>

#include <QJsonArray>
#include <QJsonObject>
#include <QJsonValue>

#include <climits>
#include <cstddef>
#include <cstdint>
#include <string>
#include <utility>
#include <vector>

#include "helpers/thread_cpu.hpp"

namespace {

using roost::sdk::ELogLevel;
using roost::sdk::Event;
using roost::sdk::Host;
using roost::sdk::Reply;
using roost::sdk::Subscription;
using roost::sdk::qt::ParseJson;
using roost::sdk::qt::ToJson;
using roost::testing::ThreadCpuNs;

class BenchPlugin {
public:
    explicit BenchPlugin(Host& host) : Host_(host) {
        volatile int ubProof = INT_MAX;  // TEMPORARY: UB proof
        ubProof = ubProof + 1;
        Start_ = Host_.Subscribe("window.bench.start",
                                 [this](const Event& event) { Start(event); });
        Parse_ = Host_.Subscribe("window.bench.parse", [this](const Event& e) {
            // The parse is what a plugin does with an event; the size of the
            // result is kept so that the work is not dropped.
            Sink_ += static_cast<std::size_t>(
                ParseJson(e.Payload).toObject().size());
            Ends_.push_back(ThreadCpuNs());
        });
        Raw_ = Host_.Subscribe("window.bench.raw", [this](const Event&) {
            Ends_.push_back(ThreadCpuNs());
        });
        Report_ = Host_.Subscribe("window.bench.report", [this](const Event&) {
            QJsonArray ends;
            for (const std::int64_t end : Ends_) {
                ends.append(static_cast<qint64>(end));
            }
            Ends_.clear();
            Report("events", "ends", ends);
        });
    }

    BenchPlugin(const BenchPlugin&) = delete;
    BenchPlugin& operator=(const BenchPlugin&) = delete;
    ~BenchPlugin() = default;

private:
    void Start(const Event& event) {
        const QJsonObject run = ParseJson(event.Payload).toObject();
        Method_ = run.value("method").toString().toStdString();
        Params_ = run.value("params").toString().toStdString();
        ParseResult_ = run.value("parse").toBool();
        Warmup_ = run.value("warmup").toInt();
        Total_ = Warmup_ + run.value("count").toInt();
        Done_ = 0;
        Samples_.clear();
        Step();
    }

    // One call; its callback starts the next, so that the trips follow each
    // other and each one is a round trip alone.
    void Step() {
        if (Done_ >= Total_) {
            QJsonArray samples;
            for (const std::int64_t sample : Samples_) {
                samples.append(static_cast<qint64>(sample));
            }
            Report("calls", "samples", samples);
            return;
        }
        const std::int64_t start = ThreadCpuNs();
        const std::uint64_t id =
            Host_.Call(Method_, Params_, [this, start](Reply reply) {
                if (ParseResult_ && reply.Ok) {
                    Sink_ += static_cast<std::size_t>(
                        ParseJson(reply.Result).toObject().size());
                }
                const std::int64_t end = ThreadCpuNs();
                if (Done_ >= Warmup_) {
                    Samples_.push_back(end - start);
                }
                ++Done_;
                Step();
            });
        if (id == 0) {
            Host_.Log(ELogLevel::Error, "the call was refused");
            Report("calls", "samples", QJsonArray());
        }
    }

    void Report(const char* kind, const char* key, const QJsonArray& values) {
        Host_.Call("bench.report",
                   ToJson(QJsonObject{{"kind", kind}, {key, values}}));
    }

    Host& Host_;
    Subscription Start_;
    Subscription Parse_;
    Subscription Raw_;
    Subscription Report_;
    std::string Method_;
    std::string Params_;
    bool ParseResult_ = false;
    int Warmup_ = 0;
    int Total_ = 0;
    int Done_ = 0;
    std::vector<std::int64_t> Samples_;
    std::vector<std::int64_t> Ends_;
    std::size_t Sink_ = 0;
};

}  // namespace

ROOST_PLUGIN_CLASS(BenchPlugin)
