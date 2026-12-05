#include "api/plugin_service.hpp"

#include <QPromise>

#include <utility>

#include "api/thread_check.hpp"

namespace roost::api {

PluginService::PluginService(IoThread& io, QObject* parent)
    : QObject(parent), Io_(io) {}

void PluginService::Fetch() {
    if (!CheckThread(*this, "PluginService::Fetch") || Fetching_) {
        return;
    }
    Fetching_ = true;
    Io_.Request(QStringLiteral("plugins.list"))
        .then(this, [this](rpc::Result answer) {
            Fetching_ = false;
            if (answer) {
                Cache_ = answer->toObject();
                Loaded_ = true;
                emit Changed();
            }
            // Each waiting List() has its own future: a future takes one
            // continuation, and the second `.then` on a shared one drops the
            // first.
            std::vector<QPromise<rpc::Result>> waiting = std::move(Waiting_);
            Waiting_.clear();
            for (QPromise<rpc::Result>& promise : waiting) {
                promise.addResult(answer);
                promise.finish();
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
    Fetch();
    return future;
}

}  // namespace roost::api
