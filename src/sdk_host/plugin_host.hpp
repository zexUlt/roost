#pragma once

#include <QByteArray>
#include <QLoggingCategory>
#include <QString>

// Needed while the SDK is 0.x.
#define ROOST_SDK_UNSTABLE_API
#include <roost/plugin.h>

namespace roost::sdk_host {

// The roost_host of one plugin (05-plugins.md, "Загрузка и рукопожатие"): the
// table the plugin gets in init and the state behind it, so that every
// callback knows who is calling from the table it receives. Of the functions
// only log works so far: it writes to the category roost.plugin.<id>. The
// others answer "not implemented" (a refused call, a failed subscribe, a
// nonzero status) and log a warning, until the host is wired to the API
// (src/api/).
//
// The table is valid until Shutdown of the plugin has returned, so the owner
// keeps this object that long. Not copyable or movable: the plugin holds its
// address.
class PluginHost : public roost_host {
public:
    // The category of the log of the plugin with this id.
    static QByteArray CategoryName(const QString& pluginId);

    explicit PluginHost(const QString& pluginId);

    PluginHost(const PluginHost&) = delete;
    PluginHost& operator=(const PluginHost&) = delete;
    PluginHost(PluginHost&&) = delete;
    PluginHost& operator=(PluginHost&&) = delete;

    const roost_host& Table() const { return *this; }

    // Cancels everything of the plugin that is pending in this host: its
    // subscriptions, its calls that have not answered and the functions queued
    // by post_to_gui, so that no callback of the plugin runs after it. The
    // window calls it before shutdown, and keeps the object until shutdown has
    // returned; never from inside a callback of the plugin. Idempotent. Nothing
    // is pending while the functions are not wired: #422 (the host over the
    // API, PR #447) fills it in.
    void Close();

private:
    // The category keeps the pointer to the name.
    QByteArray CategoryName_;
    QLoggingCategory Category_;

    friend struct PluginHostCallbacks;
};

}  // namespace roost::sdk_host
