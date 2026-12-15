#include "roostd/manifest.hpp"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonParseError>
#include <QRegularExpression>
#include <QtGlobal>

#include <algorithm>
#include <optional>
#include <utility>

#include "core/bus.hpp"
#include "core/key_chord.hpp"
#include "core/plugin_path.hpp"
#include "core/store.hpp"

// Needed while the SDK is 0.x; only the version macros are read.
#define ROOST_SDK_UNSTABLE_API
#include <roost/plugin.h>

namespace roost {

bool SdkVersionLoads(int hostMajor, int hostMinor, int declaredMajor,
                     int declaredMinor) {
    if (declaredMajor != hostMajor) {
        return false;
    }
    return hostMajor == 0 ? declaredMinor == hostMinor
                          : declaredMinor <= hostMinor;
}

namespace {

// A manifest is a few kilobytes; this only keeps a stray file from being read
// whole.
constexpr qint64 MAX_MANIFEST_SIZE = 1024 * 1024;

// Extensions of a shared library that "native.library" must leave out.
const QStringList LIBRARY_EXTENSIONS = {
    QStringLiteral(".dylib"), QStringLiteral(".so"), QStringLiteral(".dll")};

const QString MANIFEST_FILE = QStringLiteral("plugin.json");

// The longest "name", as long as the longest plugin id (core/store.cpp): it is
// one line of a list, not a description.
constexpr qsizetype MAX_NAME_LENGTH = 64;

using Checked = std::expected<void, QString>;

Checked Fail(const QString& message) { return std::unexpected(message); }

bool IsNonEmptyString(const QJsonValue& value) {
    return value.isString() && !value.toString().isEmpty();
}

// The "name" of a manifest: one line of text with a visible character, up to
// MAX_NAME_LENGTH characters (code points). Left out, the name is the id. A
// name that does not fit does not refuse the plugin (an older roostd ignored
// the key, so a manifest may carry one of its own shape): the id is the name,
// and NameProblem says why.
void ParseName(const QJsonValue& value, PluginManifest& manifest) {
    manifest.Name = manifest.Id;
    if (value.isUndefined()) {
        return;
    }
    const QString name = value.toString();
    bool fits = value.isString();
    bool visible = false;
    const auto points = name.toUcs4();
    fits = fits && points.size() <= MAX_NAME_LENGTH;
    for (const auto point : points) {
        const QChar::Category category = QChar::category(point);
        if (category == QChar::Other_Control ||
            category == QChar::Separator_Line ||
            category == QChar::Separator_Paragraph) {
            fits = false;
        }
        if (!QChar::isSpace(point) && category != QChar::Other_Format) {
            visible = true;
        }
    }
    if (!fits || !visible) {
        manifest.NameProblem =
            QStringLiteral(
                "\"name\" must be a string of one line with a visible "
                "character, at most %1 characters; the id is shown")
                .arg(MAX_NAME_LENGTH);
        return;
    }
    manifest.Name = name;
}

// Command ids follow the event name grammar: dot-separated segments of
// letters, digits, '_' and '-', such as "claude.newSession".
bool IsValidCommandId(const QJsonValue& value) {
    return value.isString() && EventBus::IsValidName(value.toString());
}

// The `menu` of a command: a menu of the macOS bar or "none". Another value
// does not refuse the plugin (the window puts the command in Session); it is
// why, for the registry to report. Empty for a good one or none.
QString MenuProblemOf(const QJsonValue& value) {
    static const QStringList MENUS{
        QStringLiteral("Edit"),    QStringLiteral("View"),
        QStringLiteral("Session"), QStringLiteral("Window"),
        QStringLiteral("Help"),    QStringLiteral("none")};
    if (value.isUndefined() ||
        (value.isString() && MENUS.contains(value.toString()))) {
        return {};
    }
    return QStringLiteral(
               "\"menu\" must be one of %1, not %2; the command is in "
               "Session")
        .arg(MENUS.join(QStringLiteral(", ")),
             value.isString() ? u'"' + value.toString() + u'"'
                              : QStringLiteral("a value that is no string"));
}

Checked ParseBackend(const QJsonValue& value, PluginManifest& manifest) {
    if (value.isUndefined()) {
        return {};
    }
    const QJsonArray command = value.toObject().value("command").toArray();
    if (!value.isObject() || command.isEmpty()) {
        return Fail(QStringLiteral(
            "\"backend\" must be {\"command\": [program, arguments...]}"));
    }
    for (const QJsonValue& part : command) {
        if (!part.isString()) {
            return Fail(
                QStringLiteral("\"backend.command\" must hold strings"));
        }
        manifest.Backend.append(part.toString());
    }
    const QString program = manifest.Backend.front();
    const std::optional<QString> resolved =
        PathInsidePlugin(manifest.Directory, program);
    if (!resolved) {
        return Fail(QStringLiteral("backend program \"%1\" must be a path "
                                   "inside the plugin directory")
                        .arg(program));
    }
    manifest.Backend.front() = *resolved;
    return {};
}

// "MAJOR.MINOR" with no sign, patch or leading zeros, or nothing if the text
// has another shape or a number that does not fit an int.
std::optional<std::pair<int, int>> ParseMajorMinor(const QString& version) {
    static const QRegularExpression SHAPE(
        QStringLiteral("^(0|[1-9][0-9]*)\\.(0|[1-9][0-9]*)$"));
    const QRegularExpressionMatch match = SHAPE.match(version);
    if (!match.hasMatch()) {
        return std::nullopt;
    }
    bool majorFits = false;
    bool minorFits = false;
    const int major = match.captured(1).toInt(&majorFits);
    const int minor = match.captured(2).toInt(&minorFits);
    if (!majorFits || !minorFits) {
        return std::nullopt;
    }
    return std::pair{major, minor};
}

// "6.8": major and minor of a Qt, no patch. The module of the plugin is built
// against one Qt, and Qt keeps binary compatibility inside a major version
// only for a minor that is not newer than the running one. roostd and the
// window are one build, so roostd's Qt stands for the window's.
Checked CheckQtVersion(const QString& version) {
    const auto parsed = ParseMajorMinor(version);
    if (!parsed) {
        return Fail(QStringLiteral("\"native.qt\" must be a Qt version such "
                                   "as \"%1.%2\"")
                        .arg(QT_VERSION_MAJOR)
                        .arg(QT_VERSION_MINOR));
    }
    const auto [major, minor] = *parsed;
    if (major != QT_VERSION_MAJOR || minor > QT_VERSION_MINOR) {
        return Fail(QStringLiteral("\"native.qt\" is %1, but this roost has "
                                   "Qt %2.%3: a module needs the same major "
                                   "version and a minor not newer")
                        .arg(version)
                        .arg(QT_VERSION_MAJOR)
                        .arg(QT_VERSION_MINOR));
    }
    return {};
}

// "0.1": major and minor of the SDK the library was built with, against the
// SDK of this roost. The window's query of the library only confirms this.
Checked CheckSdkVersion(const QString& version) {
    const auto parsed = ParseMajorMinor(version);
    if (!parsed) {
        return Fail(QStringLiteral("\"native.sdk\" must be an SDK version "
                                   "such as \"%1.%2\"")
                        .arg(ROOST_SDK_VERSION_MAJOR)
                        .arg(ROOST_SDK_VERSION_MINOR));
    }
    if (!SdkVersionLoads(ROOST_SDK_VERSION_MAJOR, ROOST_SDK_VERSION_MINOR,
                         parsed->first, parsed->second)) {
        return Fail(QStringLiteral("\"native.sdk\" is %1, but this roost has "
                                   "SDK %2.%3: a library needs the same major "
                                   "version and %4")
                        .arg(version)
                        .arg(ROOST_SDK_VERSION_MAJOR)
                        .arg(ROOST_SDK_VERSION_MINOR)
                        .arg(ROOST_SDK_VERSION_MAJOR == 0
                                 ? QStringLiteral("the same minor, as SDK "
                                                  "0.x is unstable")
                                 : QStringLiteral("a minor not newer")));
    }
    return {};
}

Checked ParseNative(const QJsonValue& value, PluginManifest& manifest) {
    if (value.isUndefined()) {
        return {};
    }
    if (!value.isObject()) {
        return Fail(QStringLiteral("\"native\" must be an object"));
    }
    const QJsonObject native = value.toObject();
    PluginNative parsed;
    const QJsonValue qt = native.value("qt");
    if (!qt.isUndefined()) {
        if (!qt.isString()) {
            return Fail(QStringLiteral("\"native.qt\" must be a string"));
        }
        if (auto checked = CheckQtVersion(qt.toString()); !checked) {
            return checked;
        }
        parsed.Qt = qt.toString();
    }
    const QJsonValue path = native.value("qmlImportPath");
    if (!path.isUndefined()) {
        if (!path.isString() ||
            !PathInsidePlugin(manifest.Directory, path.toString())) {
            return Fail(
                QStringLiteral("\"native.qmlImportPath\" must be a "
                               "path inside the plugin directory"));
        }
        parsed.QmlImportPath = path.toString();
    }
    // Both or neither: a library of unknown SDK cannot be checked, and an SDK
    // without a library says nothing the window can use.
    const QJsonValue library = native.value("library");
    const QJsonValue sdk = native.value("sdk");
    if (library.isUndefined() != sdk.isUndefined()) {
        return Fail(QStringLiteral("\"native.library\" and \"native.sdk\" "
                                   "come together: \"native.%1\" is missing")
                        .arg(library.isUndefined() ? QStringLiteral("library")
                                                   : QStringLiteral("sdk")));
    }
    if (!library.isUndefined()) {
        if (!library.isString()) {
            return Fail(QStringLiteral("\"native.library\" must be a string"));
        }
        const QString libraryPath = library.toString();
        if (!PathInsidePlugin(manifest.Directory, libraryPath)) {
            return Fail(
                QStringLiteral("\"native.library\" must be a path "
                               "inside the plugin directory"));
        }
        // roost adds the extension of the platform (design.md §5).
        for (const QString& extension : LIBRARY_EXTENSIONS) {
            if (libraryPath.endsWith(extension, Qt::CaseInsensitive)) {
                return Fail(
                    QStringLiteral("\"native.library\" must be given without "
                                   "the extension %1: roost adds it")
                        .arg(extension));
            }
        }
        if (!sdk.isString()) {
            return Fail(QStringLiteral("\"native.sdk\" must be a string"));
        }
        if (auto checked = CheckSdkVersion(sdk.toString()); !checked) {
            return checked;
        }
        parsed.Library = library.toString();
        parsed.Sdk = sdk.toString();
    }
    manifest.Native = std::move(parsed);
    return {};
}

Checked ParseCommands(const QJsonValue& value, PluginManifest& manifest) {
    if (value.isUndefined()) {
        return {};
    }
    if (!value.isArray()) {
        return Fail(
            QStringLiteral("\"contributes.commands\" must be an array"));
    }
    for (const QJsonValue& entry : value.toArray()) {
        const QJsonObject command = entry.toObject();
        const QJsonValue id = command.value("id");
        const QJsonValue title = command.value("title");
        if (!IsValidCommandId(id) || !IsNonEmptyString(title)) {
            return Fail(QStringLiteral(
                "a command needs an id such as \"plugin.doThing\" and a "
                "title"));
        }
        const QJsonValue internal = command.value("internal");
        if (!internal.isUndefined() && !internal.isBool()) {
            return Fail(
                QStringLiteral("\"internal\" of command %1 must be a boolean")
                    .arg(id.toString()));
        }
        manifest.Commands.append(
            {.Id = id.toString(),
             .Title = title.toString(),
             .MenuProblem = MenuProblemOf(command.value("menu")),
             .Internal = internal.toBool()});
    }
    return {};
}

Checked ParseKeybindings(const QJsonValue& value, PluginManifest& manifest) {
    if (value.isUndefined()) {
        return {};
    }
    if (!value.isArray()) {
        return Fail(
            QStringLiteral("\"contributes.keybindings\" must be an array"));
    }
    for (const QJsonValue& entry : value.toArray()) {
        const QJsonObject binding = entry.toObject();
        const QJsonValue command = binding.value("command");
        const QJsonValue key = binding.value("key");
        const QJsonValue mac = binding.value("mac");
        const QJsonValue when = binding.value("when");
        const QJsonValue repeat = binding.value("repeat");
        // What the chords say is the registry's to judge; here only that
        // there is something to judge.
        if (!IsValidCommandId(command) ||
            (!key.isString() && !mac.isString()) ||
            (!key.isUndefined() && !key.isString()) ||
            (!mac.isUndefined() && !mac.isString()) ||
            (!when.isUndefined() && !when.isString()) ||
            (!repeat.isUndefined() && !repeat.isBool())) {
            return Fail(QStringLiteral(
                "a keybinding needs a command id, and a \"key\" or a "
                "\"mac\" that is a string, and a \"when\" that is a string "
                "and a \"repeat\" that is a boolean if present"));
        }
        const bool declared = std::ranges::any_of(
            manifest.Commands, [&](const PluginCommand& own) {
                return own.Id == command.toString();
            });
        if (!declared) {
            return Fail(
                QStringLiteral("key %1 is bound to %2, a command the "
                               "plugin does not declare")
                    .arg(key.isString() ? key.toString() : mac.toString(),
                         command.toString()));
        }
        PluginKeybinding parsed{.Command = command.toString(),
                                .Key = std::nullopt,
                                .Mac = std::nullopt,
                                .When = when.toString(),
                                .Repeat = repeat.toBool()};
        if (key.isString()) {
            parsed.Key = key.toString();
        }
        if (mac.isString()) {
            parsed.Mac = mac.toString();
        }
        manifest.Keybindings.append(std::move(parsed));
    }
    return {};
}

Checked ParseAgents(const QJsonValue& value, PluginManifest& manifest) {
    if (value.isUndefined()) {
        return {};
    }
    if (!value.isArray()) {
        return Fail(QStringLiteral("\"contributes.agents\" must be an array"));
    }
    for (const QJsonValue& entry : value.toArray()) {
        const QJsonObject agent = entry.toObject();
        const QJsonValue id = agent.value("id");
        if (!id.isString() || !Store::IsValidPluginId(id.toString())) {
            return Fail(QStringLiteral(
                "an agent needs an id of lowercase letters, digits, '.', '_' "
                "and '-'"));
        }
        if (id.toString() == QStringLiteral("shell")) {
            return Fail(QStringLiteral(
                "the agent \"shell\" is reserved for the window's shells"));
        }
        const QJsonValue capabilities = agent.value("capabilities");
        if (!capabilities.isUndefined() && !capabilities.isArray()) {
            return Fail(
                QStringLiteral("the capabilities of agent %1 must be an array")
                    .arg(id.toString()));
        }
        PluginAgent parsed{.Id = id.toString(), .Capabilities = {}};
        for (const QJsonValue& capability : capabilities.toArray()) {
            if (!IsNonEmptyString(capability)) {
                return Fail(QStringLiteral("the capabilities of agent %1 must "
                                           "be strings")
                                .arg(id.toString()));
            }
            parsed.Capabilities.append(capability.toString());
        }
        manifest.Agents.append(std::move(parsed));
    }
    if (!manifest.Agents.isEmpty() && manifest.Backend.isEmpty()) {
        return Fail(QStringLiteral(
            "a plugin with agents needs a backend to serve them"));
    }
    return {};
}

// The "window" key: what the window does with the plugin itself. Only
// "preload" is known: the window loads the plugin before roostd answers
// plugins.list, so a plugin with a backend (which only roostd runs) cannot ask
// for it.
Checked ParseWindow(const QJsonValue& value, PluginManifest& manifest) {
    if (value.isUndefined()) {
        return {};
    }
    if (!value.isObject()) {
        return Fail(QStringLiteral("\"window\" must be an object"));
    }
    const QJsonValue preload = value.toObject().value("preload");
    if (preload.isUndefined()) {
        return {};
    }
    if (!preload.isBool()) {
        return Fail(QStringLiteral("\"window.preload\" must be a boolean"));
    }
    manifest.Preload = preload.toBool();
    if (manifest.Preload && !manifest.Backend.isEmpty()) {
        return Fail(QStringLiteral(
            "\"window.preload\" is not allowed in a plugin with a backend: "
            "the window loads it before roostd answers, and only roostd runs "
            "a backend"));
    }
    return {};
}

// The parts only the window reads are checked for their JSON type here, so a
// broken manifest fails at load rather than when a panel opens.
Checked CheckWindowParts(const QJsonObject& contributes,
                         const QString& directory) {
    const QJsonValue panels = contributes.value("panels");
    if (!panels.isUndefined() && !panels.isArray()) {
        return Fail(QStringLiteral("\"contributes.panels\" must be an array"));
    }
    // The path of the page, or an object {qml, title, icon}.
    const QJsonValue settings = contributes.value("settings");
    if (settings.isUndefined()) {
        return {};
    }
    if (settings.isObject()) {
        const QJsonObject page = settings.toObject();
        const QJsonValue qml = page.value("qml");
        if (!qml.isString() || !PathInsidePlugin(directory, qml.toString())) {
            return Fail(
                QStringLiteral("\"contributes.settings.qml\" must be a path "
                               "inside the plugin directory"));
        }
        const QJsonValue title = page.value("title");
        if (!title.isUndefined() && !title.isString()) {
            return Fail(QStringLiteral(
                "\"contributes.settings.title\" must be a string"));
        }
        // The name of a Tabler icon for the list of the categories; the window
        // takes a name it does not have as the default.
        const QJsonValue icon = page.value("icon");
        if (!icon.isUndefined() && !icon.isString()) {
            return Fail(QStringLiteral(
                "\"contributes.settings.icon\" must be a string"));
        }
        return {};
    }
    if (!settings.isString() ||
        !PathInsidePlugin(directory, settings.toString())) {
        return Fail(
            QStringLiteral("\"contributes.settings\" must be a path "
                           "inside the plugin directory, or an object "
                           "{qml, title}"));
    }
    return {};
}

// The key of a binding in the table: the chord in its normal text and the
// panel type, which cannot hold a NUL.
QString KeyOf(const KeyChord& chord, const QString& when) {
    return WriteKeyChord(chord) + QChar(u'\0') + when;
}

// The chord as the user wrote it, for a message.
QString Written(const PluginKeybinding& binding) {
    return binding.Key ? *binding.Key : binding.Mac.value_or(QString());
}

}  // namespace

std::expected<PluginManifest, QString> ParseManifest(const QByteArray& json,
                                                     const QString& directory) {
    QJsonParseError error{};
    const QJsonDocument document = QJsonDocument::fromJson(json, &error);
    if (error.error != QJsonParseError::NoError) {
        return std::unexpected(QStringLiteral("not valid JSON: %1 at offset %2")
                                   .arg(error.errorString())
                                   .arg(error.offset));
    }
    if (!document.isObject()) {
        return std::unexpected(QStringLiteral("not a JSON object"));
    }
    if (!QDir::isAbsolutePath(directory)) {
        return std::unexpected(
            QStringLiteral("plugin directory \"%1\" is not absolute")
                .arg(directory));
    }
    const QJsonObject root = document.object();

    PluginManifest manifest;
    manifest.Directory = QDir::cleanPath(directory);
    const QJsonValue id = root.value("id");
    if (!id.isString() || !Store::IsValidPluginId(id.toString())) {
        return std::unexpected(QStringLiteral(
            "\"id\" must be lowercase letters, digits, '.', '_' and '-'"));
    }
    if (Store::IsReservedPluginId(id.toString())) {
        return std::unexpected(
            QStringLiteral("\"id\" \"%1\" is reserved: the state directory "
                           "keeps a file of that name that is not a "
                           "plugin's")
                .arg(id.toString()));
    }
    if (id.toString() == QStringLiteral("window")) {
        return std::unexpected(QStringLiteral(
            "\"id\" \"window\" is reserved: the window owns the window.* "
            "names"));
    }
    manifest.Id = id.toString();
    const QJsonValue version = root.value("version");
    if (!IsNonEmptyString(version)) {
        return std::unexpected(QStringLiteral("\"version\" must be a string"));
    }
    manifest.Version = version.toString();
    ParseName(root.value("name"), manifest);
    const QJsonValue experimental = root.value("experimental");
    if (!experimental.isUndefined() && !experimental.isBool()) {
        return std::unexpected(
            QStringLiteral("\"experimental\" must be a boolean"));
    }
    manifest.Experimental = experimental.toBool();
    const QJsonValue api = root.value("api");
    if (api != QJsonValue(PLUGIN_API)) {
        return std::unexpected(
            QStringLiteral("\"api\" must be \"%1\", the API roostd serves")
                .arg(PLUGIN_API));
    }

    const QJsonValue contributes = root.value("contributes");
    if (!contributes.isUndefined() && !contributes.isObject()) {
        return std::unexpected(
            QStringLiteral("\"contributes\" must be an object"));
    }
    manifest.Contributes = contributes.toObject();

    if (auto backend = ParseBackend(root.value("backend"), manifest);
        !backend) {
        return std::unexpected(backend.error());
    }
    if (auto window = ParseWindow(root.value("window"), manifest); !window) {
        return std::unexpected(window.error());
    }
    if (auto native = ParseNative(root.value("native"), manifest); !native) {
        return std::unexpected(native.error());
    }
    // A native library loaded into the window cannot be unloaded when the
    // plugin is disabled or replaced, and a preloaded plugin is exactly the
    // one the first list may drop.
    if (manifest.Preload && manifest.Native &&
        !manifest.Native->Library.isEmpty()) {
        return std::unexpected(QStringLiteral(
            "\"window.preload\" is not allowed in a plugin with "
            "\"native.library\": a library loaded into the window cannot be "
            "unloaded when the plugin is disabled or replaced"));
    }
    if (auto commands =
            ParseCommands(manifest.Contributes.value("commands"), manifest);
        !commands) {
        return std::unexpected(commands.error());
    }
    if (auto keybindings = ParseKeybindings(
            manifest.Contributes.value("keybindings"), manifest);
        !keybindings) {
        return std::unexpected(keybindings.error());
    }
    if (auto agents =
            ParseAgents(manifest.Contributes.value("agents"), manifest);
        !agents) {
        return std::unexpected(agents.error());
    }
    if (auto parts = CheckWindowParts(manifest.Contributes, manifest.Directory);
        !parts) {
        return std::unexpected(parts.error());
    }
    return manifest;
}

std::expected<PluginManifest, QString> LoadManifest(const QString& directory) {
    const QString path = directory + u'/' + MANIFEST_FILE;
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly)) {
        return std::unexpected(
            QStringLiteral("cannot read %1: %2").arg(path, file.errorString()));
    }
    if (file.size() > MAX_MANIFEST_SIZE) {
        return std::unexpected(QStringLiteral("%1 is larger than %2 bytes")
                                   .arg(path)
                                   .arg(MAX_MANIFEST_SIZE));
    }
    auto manifest = ParseManifest(file.readAll(), directory);
    if (!manifest) {
        return std::unexpected(path + QStringLiteral(": ") + manifest.error());
    }
    return manifest;
}

QString BundledPluginsDirectory(const QString& applicationDirectory) {
    for (const QString& relative :
         {QStringLiteral("/../Resources/roost-plugins"),
          QStringLiteral("/../lib/roost/plugins"),
          QStringLiteral("/../roost-plugins")}) {
        const QString candidate =
            QDir::cleanPath(applicationDirectory + relative);
        if (QFileInfo(candidate).isDir()) {
            return candidate;
        }
    }
    return {};
}

QJsonObject PluginListEntry(const PluginManifest& plugin) {
    QJsonObject entry{
        {QStringLiteral("id"), plugin.Id},
        {QStringLiteral("name"), plugin.Name},
        {QStringLiteral("version"), plugin.Version},
        {QStringLiteral("directory"), plugin.Directory},
        {QStringLiteral("contributes"), plugin.Contributes},
    };
    // Only when declared. The window reads an absent key and an empty object
    // the same way: nothing to add to the import path.
    if (plugin.Native) {
        QJsonObject native;
        if (!plugin.Native->Qt.isEmpty()) {
            native.insert(QStringLiteral("qt"), plugin.Native->Qt);
        }
        if (!plugin.Native->QmlImportPath.isEmpty()) {
            native.insert(QStringLiteral("qmlImportPath"),
                          plugin.Native->QmlImportPath);
        }
        if (!plugin.Native->Library.isEmpty()) {
            native.insert(QStringLiteral("library"), plugin.Native->Library);
            native.insert(QStringLiteral("sdk"), plugin.Native->Sdk);
        }
        entry.insert(QStringLiteral("native"), native);
    }
    // Only when true: an older roostd never says it, and absent is false.
    if (plugin.BuiltIn) {
        entry.insert(QStringLiteral("builtIn"), true);
    }
    if (plugin.Experimental) {
        entry.insert(QStringLiteral("experimental"), true);
    }
    return entry;
}

QStringList BuiltInPluginsPath(const QString& bundledDirectory) {
    QStringList path;
    const QString variable = qEnvironmentVariable("ROOST_PLUGINS_PATH");
    for (const QString& entry :
         variable.split(QDir::listSeparator(), Qt::SkipEmptyParts)) {
        if (QDir::isAbsolutePath(entry)) {
            path.append(QDir::cleanPath(entry));
        }
    }
    // A directory named twice is listed where it first comes.
    path.removeDuplicates();
    // A variable without an absolute entry is as good as unset.
    if (path.isEmpty() && !bundledDirectory.isEmpty()) {
        path.append(QDir::cleanPath(bundledDirectory));
    }
    return path;
}

QString RemoveUserPluginsDirectory(QStringList& path,
                                   const QString& configDirectory) {
    const QString user =
        QDir::cleanPath(configDirectory + QStringLiteral("/plugins"));
    return path.removeAll(user) > 0 ? user : QString();
}

QStringList PluginSearchPath(const QString& configDirectory,
                             const QString& bundledDirectory) {
    QStringList path = BuiltInPluginsPath(bundledDirectory);
    path.append(QDir::cleanPath(configDirectory + QStringLiteral("/plugins")));
    // A directory searched twice would hold every plugin twice.
    path.removeDuplicates();
    return path;
}

QStringList FindPluginDirectories(const QStringList& searchPath) {
    QStringList found;
    for (const QString& root : searchPath) {
        const QDir directory(root);
        for (const QString& name : directory.entryList(
                 QDir::Dirs | QDir::NoDotAndDotDot, QDir::Name)) {
            const QString candidate = directory.filePath(name);
            if (QFileInfo(candidate + u'/' + MANIFEST_FILE).isFile()) {
                found.append(candidate);
            }
        }
    }
    return found;
}

bool PluginRegistry::Add(PluginManifest manifest) {
    if (const PluginManifest* loaded = Find(manifest.Id)) {
        Problems_.append(
            QStringLiteral("plugin %1 in %2 is ignored: the one in %3 "
                           "came first")
                .arg(manifest.Id, manifest.Directory, loaded->Directory));
        return false;
    }
    const std::size_t index = Plugins_.size();
    if (!manifest.NameProblem.isEmpty()) {
        Problems_.append(QStringLiteral("name of plugin %1 is ignored: %2")
                             .arg(manifest.Id, manifest.NameProblem));
    }
    // The owner of a taken name, for the message: an earlier plugin, or this
    // one if it declares the name twice.
    const auto ownerOf = [&](std::size_t owner) {
        return owner == index ? manifest.Id : Plugins_[owner].Id;
    };
    Kept kept{.Commands = QList<bool>(manifest.Commands.size(), false),
              .Keybindings = QList<bool>(manifest.Keybindings.size(), false)};
    for (qsizetype position = 0; position < manifest.Commands.size();
         ++position) {
        const PluginCommand& command = manifest.Commands[position];
        if (const auto taken = Commands_.constFind(command.Id);
            taken != Commands_.cend()) {
            Problems_.append(
                QStringLiteral("command %1 of plugin %2 is ignored: plugin %3 "
                               "has it")
                    .arg(command.Id, manifest.Id, ownerOf(*taken)));
            continue;
        }
        Commands_.insert(command.Id, index);
        kept.Commands[position] = true;
        if (!command.MenuProblem.isEmpty() && !command.Internal) {
            Problems_.append(
                QStringLiteral("menu of command %1 of plugin %2 is ignored: %3")
                    .arg(command.Id, manifest.Id, command.MenuProblem));
        }
    }
    for (qsizetype position = 0; position < manifest.Keybindings.size();
         ++position) {
        const PluginKeybinding& binding = manifest.Keybindings[position];
        const QString written = Written(binding);
        // A key runs the command of whoever owns it, so a plugin binds only
        // the commands it kept.
        if (const auto command = Commands_.constFind(binding.Command);
            command == Commands_.cend() || *command != index) {
            KeyProblem(
                command == Commands_.cend()
                    ? QStringLiteral("key %1 of plugin %2 is ignored: the "
                                     "plugin has no command %3")
                          .arg(written, manifest.Id, binding.Command)
                    : QStringLiteral("key %1 of plugin %2 is ignored: its "
                                     "command %3 belongs to plugin %4")
                          .arg(written, manifest.Id, binding.Command,
                               ownerOf(*command)));
            continue;
        }
        // The plugin is not in Plugins_ yet: its own list says it.
        // The first declaration is the one the registry keeps.
        if (std::ranges::find(manifest.Commands, binding.Command,
                              &PluginCommand::Id)
                ->Internal) {
            KeyProblem(QStringLiteral("key %1 of plugin %2 is ignored: its "
                                      "command %3 is internal")
                           .arg(written, manifest.Id, binding.Command));
            continue;
        }
        // Whether the key acts depends on the platform of the window and on
        // the other plugins' keys, which the palette explains itself; the
        // list keeps every key of an owned command.
        kept.Keybindings[position] = true;
        const auto chord = ChooseKeyChord(binding.Key, binding.Mac, Platform_);
        if (!chord) {
            KeyProblem(
                QStringLiteral("keybinding %1 of plugin %2 is ignored: %3")
                    .arg(position)
                    .arg(manifest.Id, chord.error()));
            continue;
        }
        if (!*chord) {
            // Only a `mac` on Linux: it is for the other platform.
            continue;
        }
        // A key that the terminal or a field of text needs, bound for any
        // panel (design.md §16). A contribution has no `command: null`, so
        // none is exempt.
        if (IsBareKey(**chord) && binding.When.isEmpty()) {
            KeyProblem(
                QStringLiteral("keybinding %1 of plugin %2 is ignored: %3 has "
                               "no Cmd, Ctrl or Alt: without \"when\" it "
                               "would take the text typed into any panel")
                    .arg(position)
                    .arg(manifest.Id, WriteKeyChord(**chord)));
            continue;
        }
        const QString key = KeyOf(**chord, binding.When);
        if (const auto taken = Keys_.constFind(key); taken != Keys_.cend()) {
            KeyProblem(
                QStringLiteral("key %1%2 of plugin %3 is ignored: plugin %4 "
                               "binds it")
                    .arg(WriteKeyChord(**chord),
                         binding.When.isEmpty()
                             ? QString()
                             : QStringLiteral(" (when %1)").arg(binding.When),
                         manifest.Id, ownerOf(*taken)));
            continue;
        }
        Keys_.insert(key, index);
        KeyContributions_.push_back({**chord, binding.When, binding.Command,
                                     manifest.Id, binding.Repeat});
    }
    for (const PluginAgent& agent : manifest.Agents) {
        if (const auto taken = Agents_.constFind(agent.Id);
            taken != Agents_.cend()) {
            Problems_.append(
                QStringLiteral("agent %1 of plugin %2 is ignored: plugin %3 "
                               "serves it")
                    .arg(agent.Id, manifest.Id, ownerOf(*taken)));
            continue;
        }
        Agents_.insert(agent.Id, index);
    }
    ById_.insert(manifest.Id, index);
    Kept_.push_back(std::move(kept));
    Plugins_.push_back(std::move(manifest));
    return true;
}

namespace {

// The entries of `contributes.<key>` at the positions that were kept.
QJsonArray KeptEntries(const QJsonValue& declared, const QList<bool>& kept) {
    QJsonArray entries;
    const QJsonArray all = declared.toArray();
    for (qsizetype position = 0; position < all.size(); ++position) {
        if (position < kept.size() && kept[position]) {
            entries.append(all[position]);
        }
    }
    return entries;
}

}  // namespace

QJsonObject PluginRegistry::ListEntry(const PluginManifest& plugin) const {
    QJsonObject entry = PluginListEntry(plugin);
    const auto index = ById_.constFind(plugin.Id);
    if (index == ById_.cend() || &Plugins_[*index] != &plugin) {
        return entry;
    }
    const Kept& kept = Kept_[*index];
    QJsonObject contributes = plugin.Contributes;
    // Only what is declared: an absent key stays absent.
    if (contributes.contains(QStringLiteral("commands"))) {
        contributes.insert(
            QStringLiteral("commands"),
            KeptEntries(contributes.value("commands"), kept.Commands));
    }
    if (contributes.contains(QStringLiteral("keybindings"))) {
        contributes.insert(
            QStringLiteral("keybindings"),
            KeptEntries(contributes.value("keybindings"), kept.Keybindings));
    }
    entry.insert(QStringLiteral("contributes"), contributes);
    return entry;
}

void PluginRegistry::KeyProblem(QString problem) {
    KeyProblems_.append(problem);
    Problems_.append(std::move(problem));
}

void PluginRegistry::AddProblem(QString problem) {
    Problems_.append(std::move(problem));
}

void PluginRegistry::AddDisabled(const QString& pluginId, const QString& name,
                                 bool experimental) {
    if (!Disabled_.contains(pluginId)) {
        Disabled_.append(pluginId);
        DisabledNames_.insert(pluginId, name);
        if (experimental) {
            DisabledExperimental_.append(pluginId);
        }
    }
}

const PluginManifest* PluginRegistry::Find(const QString& pluginId) const {
    const auto it = ById_.constFind(pluginId);
    return it == ById_.cend() ? nullptr : &Plugins_[*it];
}

const PluginManifest* PluginRegistry::CommandOwner(
    const QString& commandId) const {
    const auto it = Commands_.constFind(commandId);
    return it == Commands_.cend() ? nullptr : &Plugins_[*it];
}

bool PluginRegistry::IsInternalCommand(const QString& commandId) const {
    const PluginManifest* owner = CommandOwner(commandId);
    // The first declaration is the one the registry keeps.
    return owner != nullptr &&
           std::ranges::find(owner->Commands, commandId, &PluginCommand::Id)
               ->Internal;
}

const PluginManifest* PluginRegistry::AgentOwner(const QString& agentId) const {
    const auto it = Agents_.constFind(agentId);
    return it == Agents_.cend() ? nullptr : &Plugins_[*it];
}

const PluginManifest* PluginRegistry::KeyOwner(const QString& key,
                                               const QString& when) const {
    const auto chord = ParseKeyChord(key, Platform_);
    return chord ? KeyOwner(*chord, when) : nullptr;
}

const PluginManifest* PluginRegistry::KeyOwner(const KeyChord& chord,
                                               const QString& when) const {
    const auto it = Keys_.constFind(KeyOf(chord, when));
    return it == Keys_.cend() ? nullptr : &Plugins_[*it];
}

}  // namespace roost
