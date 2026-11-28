#include "sdk_host/plugin_host.hpp"

#include <QString>
#include <QtLogging>

namespace roost::sdk_host {

// The functions of the table. The plugin passes back the table it got, which
// is the PluginHost itself.
struct PluginHostCallbacks {
    static const PluginHost& Of(const roost_host* host) {
        return *static_cast<const PluginHost*>(host);
    }

    // The warning of a function that is not wired yet.
    static void NotImplemented(const roost_host* host, const char* function) {
        const PluginHost& self = Of(host);
        if (self.Category_.isWarningEnabled()) {
            QMessageLogger(nullptr, 0, nullptr, self.Category_.categoryName())
                    .warning()
                    .noquote()
                << QStringLiteral("%1 is not implemented yet")
                       .arg(QLatin1String(function));
        }
    }

    static uint64_t Call(const roost_host* host, const char* /*method*/,
                         const char* /*payload*/, size_t /*payloadSize*/,
                         roost_call_callback /*cb*/, void* /*user*/) {
        NotImplemented(host, "call");
        return 0;
    }

    static uint64_t Subscribe(const roost_host* host, const char* /*pattern*/,
                              roost_event_callback /*cb*/, void* /*user*/) {
        NotImplemented(host, "subscribe");
        return 0;
    }

    static void Unsubscribe(const roost_host* host, uint64_t /*subscription*/) {
        NotImplemented(host, "unsubscribe");
    }

    static int32_t Publish(const roost_host* host, const char* /*name*/,
                           const char* /*payload*/, size_t /*payloadSize*/) {
        NotImplemented(host, "publish");
        return -1;
    }

    static int32_t PostToGui(const roost_host* host, roost_gui_callback /*fn*/,
                             void* /*user*/) {
        NotImplemented(host, "post_to_gui");
        return -1;
    }

    // Any thread: the category is only read, and Qt's logging is thread safe.
    static void Log(const roost_host* host, int32_t level, const char* message,
                    size_t messageSize) {
        const PluginHost& self = Of(host);
        const QLoggingCategory& category = self.Category_;
        const QString text =
            message != nullptr
                ? QString::fromUtf8(message,
                                    static_cast<qsizetype>(messageSize))
                : QString();
        QMessageLogger logger(nullptr, 0, nullptr, category.categoryName());
        switch (level) {
            case ROOST_LOG_DEBUG:
                if (category.isDebugEnabled()) {
                    logger.debug().noquote() << text;
                }
                break;
            case ROOST_LOG_INFO:
                if (category.isInfoEnabled()) {
                    logger.info().noquote() << text;
                }
                break;
            case ROOST_LOG_ERROR:
                if (category.isCriticalEnabled()) {
                    logger.critical().noquote() << text;
                }
                break;
            default:
                // ROOST_LOG_WARNING, and a level this roost does not know.
                if (category.isWarningEnabled()) {
                    logger.warning().noquote() << text;
                }
                break;
        }
    }
};

void PluginHost::Close() {
    // Nothing to cancel until the host functions are real (#422): call and
    // subscribe refuse, so no subscription or pending call exists.
}

QByteArray PluginHost::CategoryName(const QString& pluginId) {
    return QByteArrayLiteral("roost.plugin.") + pluginId.toUtf8();
}

PluginHost::PluginHost(const QString& pluginId)
    : roost_host{},
      CategoryName_(CategoryName(pluginId)),
      Category_(CategoryName_.constData(), QtInfoMsg) {
    struct_size = sizeof(roost_host);
    sdk_minor = ROOST_SDK_VERSION_MINOR;
    call = &PluginHostCallbacks::Call;
    subscribe = &PluginHostCallbacks::Subscribe;
    unsubscribe = &PluginHostCallbacks::Unsubscribe;
    publish = &PluginHostCallbacks::Publish;
    post_to_gui = &PluginHostCallbacks::PostToGui;
    log = &PluginHostCallbacks::Log;
}

}  // namespace roost::sdk_host
