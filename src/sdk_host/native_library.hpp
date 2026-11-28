#pragma once

#include <QLibrary>
#include <QString>

// Needed while the SDK is 0.x.
#define ROOST_SDK_UNSTABLE_API
#include <roost/plugin.h>

#include <expected>

#include "sdk_host/host.hpp"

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
// path (so a symlink and its target are one image), until exit. Each library is
// loaded with the local scope of dlopen, so two plugins may export the same
// names.
//
// The state of init belongs to the image, not to the handle: Open of the same
// file again gives another handle to the same image, and at most one init is
// live in an image. A second Init while one is live is refused whichever handle
// asks, and Shutdown on any handle ends it. After Shutdown, Init runs init once
// more in the same image.
//
// A handle is move-only; the moved-from one is empty (Init refuses, Shutdown
// does nothing, IsInitialized is false). The handle that called Init must not
// be destroyed before Shutdown: the plugin would keep a dangling roost_host*.
// The destructor asserts it (and warns in a release build).
class NativeLibrary {
public:
    // Loads <directory>/<spec.Library> plus the extension of the platform
    // (.dylib on macOS, .so elsewhere) and checks the answer of its query
    // against the manifest: the id, the SDK version (it must load in the SDK
    // of this window, as roostd checks it, and equal the one of the library),
    // the Qt version the library links (it must equal spec.Qt; a library that
    // links no Qt answers "" and is not checked), a known encoding and a
    // struct_size that covers the fields of SDK 0.1. `directory` is absolute;
    // the library is a path inside it, checked on the text, as roostd checks
    // it. All symbols are resolved at load: an undefined one is a refusal here,
    // not a crash at the first call. init is not called. The error is a message
    // for the user.
    static std::expected<NativeLibrary, QString> Open(const QString& pluginId,
                                                      const QString& directory,
                                                      const NativeSpec& spec);

    NativeLibrary(const NativeLibrary&) = delete;
    NativeLibrary& operator=(const NativeLibrary&) = delete;
    NativeLibrary(NativeLibrary&& other) noexcept;
    NativeLibrary& operator=(NativeLibrary&& other) noexcept;
    ~NativeLibrary();

    // The answer of query, static storage of the library. Not on an empty
    // handle.
    const roost_plugin_info& Info() const { return *Info_; }

    // Calls init with the table of the plugin, which stays valid until
    // Shutdown has returned. A refusal is an error with the id of the plugin:
    // init is live already in this image, or returned nonzero (then the plugin
    // has cleaned up after itself, Shutdown does nothing, and the host is
    // closed before this returns: nothing the failed init left pending, a
    // call or a queued function, runs in the event loop that comes next).
    std::expected<void, QString> Init(Host& host);

    // Calls shutdown if init is live in the image. The library stays loaded.
    void Shutdown();

    // Whether init is live in the image of this handle.
    bool IsInitialized() const;

    // Whether this handle is the one that called the live init (it follows a
    // move). Only that handle must not be destroyed before Shutdown.
    bool OwnsLiveInit() const;

    // The load hints of the library, for tests: it is loaded with the local
    // scope (no ExportExternalSymbolsHint) and with all symbols resolved.
    QLibrary::LoadHints LoadHints() const;

private:
    NativeLibrary(LibraryImage& image, const roost_plugin_info& info)
        : Image_(&image), Info_(&info) {}

    // Warns, and asserts, if this handle called the live init.
    void CheckNotLive() const;

    LibraryImage* Image_;
    const roost_plugin_info* Info_;
};

}  // namespace roost::sdk_host
