#include "api/plugin_service.hpp"

#include <QPromise>

#include <utility>

#include "api/thread_check.hpp"

namespace roost::api {

PluginService::PluginService(IoThread& io, BusService& bus, QObject* parent)
    : QObject(parent), Io_(io), Bus_(bus) {
    // The listener outlives a lost connection: Api resubscribes after hello,
    // and Fetch there reads the list anyway.
    static_cast<void>(
        Bus_.Subscribe(QStringLiteral("plugins.changed"), this,
                       [this](const QString& /*name*/,
                              const rpc::Value& /*payload*/) { Fetch(); }));
}

void PluginService::Take(const rpc::Result& answer) {
    if (answer) {
        Cache_ = answer->toObject();
        Loaded_ = true;
        emit Changed();
    }
}

QFuture<rpc::Result> PluginService::Reload() {
    if (!CheckThread(*this, "PluginService::Reload")) {
        return rpc::Ready(std::unexpected(WrongThread()));
    }
    return Io_.Request(QStringLiteral("plugins.reload"))
        .then(this, [this](rpc::Result answer) {
            Take(answer);
            return answer;
        });
}

void PluginService::Fetch() {
    if (!CheckThread(*this, "PluginService::Fetch")) {
        return;
    }
    if (Fetching_) {
        FetchAgain_ = true;
        return;
    }
    Fetching_ = true;
    Io_.Request(QStringLiteral("plugins.list"))
        .then(this, [this](rpc::Result answer) {
            Fetching_ = false;
            Take(answer);
            // Each waiting List() has its own future: a future takes one
            // continuation, and the second `.then` on a shared one drops the
            // first.
            std::vector<QPromise<rpc::Result>> waiting = std::move(Waiting_);
            Waiting_.clear();
            for (QPromise<rpc::Result>& promise : waiting) {
                promise.addResult(answer);
                promise.finish();
            }
            if (std::exchange(FetchAgain_, false)) {
                Fetch();
            }
        });
}

bool PluginService::IsLoaded() const {
    return CheckThread(*this, "PluginService::IsLoaded") && Loaded_;
}

const QJsonObject& PluginService::Plugins() const {
    static const QJsonObject NONE;
    return CheckThread(*this, "PluginService::Plugins") ? Cache_ : NONE;
}

QFuture<rpc::Result> PluginService::List() {
    if (!CheckThread(*this, "PluginService::List")) {
        return rpc::Ready(std::unexpected(WrongThread()));
    }
    if (Loaded_) {
        return rpc::Ready(QJsonValue(Cache_));
    }
    QPromise<rpc::Result> promise;
    promise.start();
    QFuture<rpc::Result> future = promise.future();
    Waiting_.push_back(std::move(promise));
    // The fetch in flight answers this call too: no second one.
    if (!Fetching_) {
        Fetch();
    }
    return future;
}

}  // namespace roost::api
