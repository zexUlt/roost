#pragma once

#include <QString>

// Needed while the SDK is 0.x.
#define ROOST_SDK_UNSTABLE_API
#include <roost/plugin.h>

#include <expected>

namespace roost::sdk_host {

// The loaded image of a library, owned by the process registry.
struct LibraryImage;

// The "native" key of a manifest roostd has checked (src/roostd/manifest.hpp,
// PluginNative), as the window gets it from plugins.list.
struct NativeSpec {
    // Relative to the plugin directory, without the extension.
    QString Library;
    // "MAJOR.MINOR" of the SDK the library was built with.
    QString Sdk;
    // "6.N" of the Qt of the QML module of the plugin; empty if left out.
    QString Qt;
};

// A native library of a plugin, loaded through QLibrary (05-plugins.md,
// "Загрузка и рукопожатие"). Window only, GUI thread only.
//
// A library is never unloaded: it stays in a process registry, by canonical
// path, until exit. Opening the same file again gives a handle to the same
// image, and Init after Shutdown runs init once more in it. Each library is
// loaded with the local scope of dlopen (QLibrary's default), so two plugins
// may export the same names.
class NativeLibrary {
public:
    // Loads <directory>/<spec.Library> plus the extension of the platform
    // (.dylib on macOS, .so elsewhere) and checks the answer of its query
    // against the manifest: the id, the SDK version, the Qt version the
    // library links (it must equal spec.Qt; a library that links no Qt
    // answers "" and is not checked), a known encoding and a struct_size that
    // covers the fields of SDK 0.1. `directory` is absolute; the library is a
    // path inside it, checked on the text, as roostd checks it. init is not
    // called. The error is a message for the user.
    static std::expected<NativeLibrary, QString> Open(const QString& pluginId,
                                                      const QString& directory,
                                                      const NativeSpec& spec);

    // The answer of query, static storage of the library.
    const roost_plugin_info& Info() const { return *Info_; }

    // Calls init with the table of the plugin, which stays valid until
    // Shutdown has returned. A nonzero result is a refusal: the plugin has
    // cleaned up after itself and Shutdown does nothing. Not twice in a row.
    std::expected<void, QString> Init(const roost_host& host);

    // Calls shutdown if Init succeeded. The library stays loaded.
    void Shutdown();

    bool IsInitialized() const { return Initialized_; }

private:
    NativeLibrary(LibraryImage& image, const roost_plugin_info& info)
        : Image_(&image), Info_(&info) {}

    LibraryImage* Image_;
    const roost_plugin_info* Info_;
    void* Context_ = nullptr;
    bool Initialized_ = false;
};

}  // namespace roost::sdk_host
