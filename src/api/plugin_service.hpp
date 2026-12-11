#pragma once

#include <QFuture>
#include <QJsonObject>
#include <QObject>
#include <QPromise>

#include <vector>

#include "api/bus_service.hpp"
#include "core/rpc.hpp"
#include "terminal/io_thread.hpp"

namespace roost::api {

// The plugins roostd has loaded (plugins.list, design.md §4), fetched once
// after the connection comes up and kept. Use it from the GUI thread.
class PluginService : public QObject {
    Q_OBJECT

public:
    PluginService(IoThread& io, BusService& bus, QObject* parent = nullptr);

    // Asks roostd for the list and replaces the cache with it; Changed
    // follows. Api calls it once the connection is up. A call while a fetch
    // is in flight is not lost: one more fetch follows it, so the cache ends
    // with the answer to the last call.
    void Fetch();

    // Asks roostd to scan the plugin directories again (plugins.reload) and
    // takes its answer as the list; Changed follows. The future has the answer.
    QFuture<rpc::Result> Reload();

    bool IsLoaded() const;

    // {plugins, problems} as roostd answered; empty until the first fetch
    // has finished.
    const QJsonObject& Plugins() const;

    // The cached answer. Before the first fetch has finished, a future of its
    // own for each call, finished with the answer of that fetch (started here
    // if none is running), so a failed fetch is retried by the next call.
    QFuture<rpc::Result> List();

signals:
    void Changed();

private:
    void Subscribe();
    void Take(const rpc::Result& answer);

    IoThread& Io_;
    BusService& Bus_;
    bool FetchAgain_ = false;
    QJsonObject Cache_;
    bool Loaded_ = false;
    bool Fetching_ = false;
    // The List() calls that wait for the fetch in flight, one promise each.
    std::vector<QPromise<rpc::Result>> Waiting_;
};

}  // namespace roost::api
