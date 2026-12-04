#include "sdk_host/native_library.hpp"

#include <QDir>
#include <QFileInfo>
#include <QLibrary>
#include <QRegularExpression>

#include <map>
#include <memory>
#include <optional>
#include <utility>

namespace roost::sdk_host {

// A loaded library and its three functions. Never destroyed: QLibrary does not
// unload on destruction, and the registry outlives static destruction.
struct LibraryImage {
    QLibrary Library;
    roost_plugin_query_fn Query = nullptr;
    roost_plugin_init_fn Init = nullptr;
    roost_plugin_shutdown_fn Shutdown = nullptr;
    // The state of init: one live init at most. Owner is the handle that
    // called it (it follows a move), null if that handle is gone without
    // Shutdown.
    bool Initialized = false;
    void* Context = nullptr;
    const NativeLibrary* Owner = nullptr;

    explicit LibraryImage(const QString& path) : Library(path) {
        // Local scope (no ExportExternalSymbolsHint: two plugins may export the
        // same names), every symbol resolved at load so an undefined one is a
        // refusal there, and never unloaded.
        Library.setLoadHints(QLibrary::ResolveAllSymbolsHint |
                             QLibrary::PreventUnloadHint);
    }
};

namespace {

#ifdef Q_OS_MACOS
constexpr const char* LIBRARY_SUFFIX = ".dylib";
#else
constexpr const char* LIBRARY_SUFFIX = ".so";
#endif

using Registry = std::map<QString, std::unique_ptr<LibraryImage>>;

// By canonical path. GUI thread only; leaked on purpose, as libraries stay
// loaded until exit.
Registry& Images() {
    static Registry& images = *new Registry;
    return images;
}

// The path a manifest names, if it stays inside the plugin directory: the same
// rule as roostd's check of backend paths and PluginLoader, on the text,
// symlinks are not followed.
QString InsidePlugin(const QString& directory, const QString& path) {
    if (directory.isEmpty() || !QDir::isAbsolutePath(directory)) {
        return {};
    }
    const QString resolved =
        QDir::cleanPath(directory + QLatin1Char('/') + path);
    if (path.isEmpty() || QDir::isAbsolutePath(path) ||
        !resolved.startsWith(directory + QLatin1Char('/'))) {
        return {};
    }
    return resolved;
}

// Whether a library built with the declared SDK loads in this window's SDK:
// the rule of SdkVersionLoads of roostd (src/roostd/manifest.cpp), which the
// window does not link.
bool SdkLoads(uint32_t declaredMajor, uint32_t declaredMinor) {
    if (declaredMajor != ROOST_SDK_VERSION_MAJOR) {
        return false;
    }
    return ROOST_SDK_VERSION_MAJOR == 0
               ? declaredMinor == ROOST_SDK_VERSION_MINOR
               : declaredMinor <= ROOST_SDK_VERSION_MINOR;
}

// "MAJOR.MINOR" as roostd checked it.
std::optional<std::pair<uint32_t, uint32_t>> ParseSdk(const QString& version) {
    static const QRegularExpression SHAPE(
        QStringLiteral("^(0|[1-9][0-9]{0,8})\\.(0|[1-9][0-9]{0,8})$"));
    const QRegularExpressionMatch match = SHAPE.match(version);
    if (!match.hasMatch()) {
        return std::nullopt;
    }
    return std::pair{match.captured(1).toUInt(), match.captured(2).toUInt()};
}

}  // namespace

std::expected<NativeLibrary, QString> NativeLibrary::Open(
    const QString& pluginId, const QString& directory, const NativeSpec& spec) {
    const QString prefix = QStringLiteral("plugin %1: ").arg(pluginId);
    const auto fail = [&prefix](const QString& message) {
        return std::unexpected(prefix + message);
    };

    // The extension is added to a path that is checked without it.
    const QString path = InsidePlugin(directory, spec.Library);
    if (path.isEmpty()) {
        return fail(QStringLiteral("native library \"%1\" is not a path "
                                   "inside the plugin directory")
                        .arg(spec.Library));
    }
    const auto declaredSdk = ParseSdk(spec.Sdk);
    if (!declaredSdk) {
        return fail(QStringLiteral("native.sdk \"%1\" is not an SDK version")
                        .arg(spec.Sdk));
    }
    if (!SdkLoads(declaredSdk->first, declaredSdk->second)) {
        return fail(QStringLiteral("native.sdk \"%1\" does not load in this "
                                   "roost with SDK %2.%3: a library needs the "
                                   "same major version and %4")
                        .arg(spec.Sdk)
                        .arg(ROOST_SDK_VERSION_MAJOR)
                        .arg(ROOST_SDK_VERSION_MINOR)
                        .arg(ROOST_SDK_VERSION_MAJOR == 0
                                 ? QStringLiteral("the same minor, as SDK 0.x "
                                                  "is unstable")
                                 : QStringLiteral("a minor not newer")));
    }
    const QString file = path + QLatin1String(LIBRARY_SUFFIX);
    const QString canonical = QFileInfo(file).canonicalFilePath();
    if (canonical.isEmpty()) {
        return fail(
            QStringLiteral("native library %1 does not exist").arg(file));
    }

    Registry& images = Images();
    auto found = images.find(canonical);
    if (found == images.end()) {
        auto image = std::make_unique<LibraryImage>(canonical);
        if (!image->Library.load()) {
            return fail(QStringLiteral("cannot load %1: %2")
                            .arg(canonical, image->Library.errorString()));
        }
        // From here the library is loaded for good, even if the handshake
        // refuses it: its initializers have run and it cannot be taken back.
        found = images.emplace(canonical, std::move(image)).first;
    }
    LibraryImage& image = *found->second;

    const auto resolve = [&image](const char* name, auto& function) {
        function =
            reinterpret_cast<std::remove_reference_t<decltype(function)>>(
                image.Library.resolve(name));
        return function != nullptr;
    };
    if (!resolve("roost_plugin_query", image.Query) ||
        !resolve("roost_plugin_init", image.Init) ||
        !resolve("roost_plugin_shutdown", image.Shutdown)) {
        const char* missing = image.Query == nullptr  ? "roost_plugin_query"
                              : image.Init == nullptr ? "roost_plugin_init"
                                                      : "roost_plugin_shutdown";
        return fail(QStringLiteral("%1 does not export %2: %3")
                        .arg(canonical, QLatin1String(missing),
                             image.Library.errorString()));
    }

    const roost_plugin_info* info = image.Query();
    if (info == nullptr) {
        return fail(QStringLiteral("roost_plugin_query of %1 returned null")
                        .arg(canonical));
    }
    // The first four fields are a frozen prefix: they are read whatever the
    // version, so the rest waits until struct_size covers it.
    if (!ROOST_HAS_FIELD(info, roost_plugin_info, id)) {
        return fail(QStringLiteral("struct_size %1 of the answer of query is "
                                   "too small for the id")
                        .arg(info->struct_size));
    }
    if (info->id == nullptr) {
        return fail(QStringLiteral("the library gives no id, the manifest says "
                                   "\"%1\"")
                        .arg(pluginId));
    }
    if (QString::fromUtf8(info->id) != pluginId) {
        return fail(QStringLiteral("the library says its id is \"%1\", the "
                                   "manifest says \"%2\"")
                        .arg(QString::fromUtf8(info->id), pluginId));
    }
    if (info->sdk_major != declaredSdk->first ||
        info->sdk_minor != declaredSdk->second) {
        return fail(QStringLiteral("the library is built with SDK %1.%2, the "
                                   "manifest says %3")
                        .arg(info->sdk_major)
                        .arg(info->sdk_minor)
                        .arg(spec.Sdk));
    }
    if (!ROOST_HAS_FIELD(info, roost_plugin_info, reserved)) {
        return fail(QStringLiteral("struct_size %1 of the answer of query "
                                   "does not cover the fields of SDK 0.1 (%2)")
                        .arg(info->struct_size)
                        .arg(sizeof(roost_plugin_info)));
    }
    if (info->qt_version == nullptr) {
        return fail(QStringLiteral("the library gives no qt_version"));
    }
    const QString libraryQt = QString::fromUtf8(info->qt_version);
    if (!libraryQt.isEmpty() && libraryQt != spec.Qt) {
        return fail(QStringLiteral("the library links Qt %1, the manifest "
                                   "says native.qt \"%2\"")
                        .arg(libraryQt, spec.Qt));
    }
    if (info->encoding != ROOST_ENCODING_JSON) {
        return fail(QStringLiteral("the library declares encoding %1, which "
                                   "this roost does not know")
                        .arg(info->encoding));
    }
    return NativeLibrary(image, *info);
}

NativeLibrary::NativeLibrary(NativeLibrary&& other) noexcept
    : Image_(std::exchange(other.Image_, nullptr)),
      Info_(std::exchange(other.Info_, nullptr)) {
    if (Image_ != nullptr && Image_->Owner == &other) {
        Image_->Owner = this;
    }
}

NativeLibrary& NativeLibrary::operator=(NativeLibrary&& other) noexcept {
    if (this != &other) {
        CheckNotLive();
        Image_ = std::exchange(other.Image_, nullptr);
        Info_ = std::exchange(other.Info_, nullptr);
        if (Image_ != nullptr && Image_->Owner == &other) {
            Image_->Owner = this;
        }
    }
    return *this;
}

NativeLibrary::~NativeLibrary() { CheckNotLive(); }

void NativeLibrary::CheckNotLive() const {
    if (OwnsLiveInit()) {
        // The plugin keeps the roost_host it was given; nobody will tell it
        // that it is gone. The image stays initialized so that no second init
        // runs over it.
        Image_->Owner = nullptr;
        qWarning(
            "plugin %s: the handle that called init is destroyed before "
            "Shutdown; the plugin stays initialized",
            Info_->id);
        Q_ASSERT(false);
    }
}

bool NativeLibrary::OwnsLiveInit() const {
    return Image_ != nullptr && Image_->Owner == this;
}

bool NativeLibrary::IsInitialized() const {
    return Image_ != nullptr && Image_->Initialized;
}

QLibrary::LoadHints NativeLibrary::LoadHints() const {
    return Image_->Library.loadHints();
}

std::expected<void, QString> NativeLibrary::Init(Host& host) {
    if (Image_ == nullptr) {
        return std::unexpected(QStringLiteral("init on an empty handle"));
    }
    const QString prefix =
        QStringLiteral("plugin %1: ").arg(QString::fromUtf8(Info_->id));
    if (Image_->Initialized) {
        return std::unexpected(
            prefix + QStringLiteral("init is live in this library already, "
                                    "shutdown ends it"));
    }
    void* context = nullptr;
    const int32_t status = Image_->Init(&host.Table(), &context);
    if (status != 0) {
        // What init asked of the host before it failed (a call, a function for
        // post_to_gui) is cancelled with its user pointers, which the plugin
        // has freed: no callback of this plugin runs, and shutdown is not
        // called.
        host.Close();
        return std::unexpected(prefix +
                               QStringLiteral("init returned %1").arg(status));
    }
    Image_->Context = context;
    Image_->Initialized = true;
    Image_->Owner = this;
    return {};
}

void NativeLibrary::Shutdown() {
    if (!IsInitialized()) {
        return;
    }
    Image_->Initialized = false;
    Image_->Owner = nullptr;
    Image_->Shutdown(std::exchange(Image_->Context, nullptr));
}

}  // namespace roost::sdk_host
