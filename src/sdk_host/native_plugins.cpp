#include "sdk_host/native_plugins.hpp"

#include <QDir>
#include <QFile>
#include <QRegularExpression>
#include <QtLogging>

#include <map>
#include <utility>

namespace roost::sdk_host {

namespace {

// The QML module URIs that plugins of this process shipped, by plugin id.
// Qt registers the types of a module process-wide when its library loads, and
// keeps them until exit: a second library with the same URI aborts the process
// ("Cannot add multiple registrations"), even after the first plugin is
// unloaded. So a claim is not released. GUI thread only; leaked on purpose, as
// the libraries are.
std::map<QString, QString>& ModuleOwners() {
    static auto& owners = *new std::map<QString, QString>;
    return owners;
}

// The URI of the `module` line of the qmldir next to the library, which is
// where the Qt tier puts it (05-plugins.md); empty if the file is not there or
// has no such line. Lines are read as qmldir does: comments start with #.
QString ModuleOfLibrary(const QString& directory, const QString& library) {
    const QString file = QDir::cleanPath(
        directory + QLatin1Char('/') + library + QStringLiteral("/../qmldir"));
    QFile qmldir(file);
    if (!qmldir.open(QIODevice::ReadOnly)) {
        return {};
    }
    static const QRegularExpression MODULE(
        QStringLiteral("^module[ \\t]+([^ \\t#]+)"));
    for (const QByteArray& line : qmldir.readAll().split('\n')) {
        const QRegularExpressionMatch match =
            MODULE.match(QString::fromUtf8(line).trimmed());
        if (match.hasMatch()) {
            return match.captured(1);
        }
    }
    return {};
}

}  // namespace

NativePlugins::NativePlugins(api::Api& api) : Api_(api) {}

NativePlugins::~NativePlugins() {
    // A handle must not go with a live init (NativeLibrary).
    while (!Plugins_.empty()) {
        Unload(Plugins_.begin()->first);
    }
}

std::expected<void, QString> NativePlugins::Load(const QString& pluginId,
                                                 const QString& directory,
                                                 const NativeSpec& spec) {
    // A second Load without Unload is a bug of the caller: the plugin may
    // have live QML, and shutting it down here would pull the library from
    // under it.
    if (Plugins_.contains(pluginId)) {
        qWarning(
            "roost: plugin %s is loaded already; the second load is "
            "refused",
            qPrintable(pluginId));
        return std::unexpected(
            QStringLiteral("plugin %1: already loaded").arg(pluginId));
    }
    // Before the library is opened: opening it registers its module. The
    // claim is made at once and stays whatever the handshake says, as a
    // refused library is loaded for good (NativeLibrary::Open).
    const QString module = ModuleOfLibrary(directory, spec.Library);
    if (!module.isEmpty()) {
        const auto owner = ModuleOwners().find(module);
        if (owner != ModuleOwners().end() && owner->second != pluginId) {
            return std::unexpected(
                QStringLiteral("plugin %1: the QML module %2 is shipped by "
                               "plugin %3 already")
                    .arg(pluginId, module, owner->second));
        }
        ModuleOwners().emplace(module, pluginId);
    }
    auto library = NativeLibrary::Open(pluginId, directory, spec);
    if (!library) {
        return std::unexpected(library.error());
    }
    auto host = std::make_unique<Host>(Api_, pluginId);
    if (auto initialized = library->Init(*host); !initialized) {
        return std::unexpected(initialized.error());
    }
    Plugins_.emplace(pluginId,
                     Entry{std::move(host), std::move(library.value())});
    return {};
}

void NativePlugins::Unload(const QString& pluginId) {
    const auto found = Plugins_.find(pluginId);
    if (found == Plugins_.end()) {
        return;
    }
    // Out of the map first: the table must stay valid while shutdown runs, and
    // a call back into this class from the plugin finds nothing.
    Entry entry = std::move(found->second);
    Plugins_.erase(found);
    entry.Table->Close();
    entry.Library.Shutdown();
}

bool NativePlugins::IsLoaded(const QString& pluginId) const {
    return Plugins_.contains(pluginId);
}

}  // namespace roost::sdk_host
