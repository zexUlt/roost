/*
 * roost/plugin.h: the C ABI of native plugins (docs/design/05-plugins.md,
 * docs/design/adr/013-native-plugins-c-abi.md).
 *
 * C11, fixed-width integers, no Qt and no C++ types. The header is usable from
 * C++17 and newer, on LP64 targets only (64-bit pointers and size_t: the
 * layout is pinned for them, tests/fixtures/sdk). A plugin is a shared library
 * that exports three functions, roost_plugin_query, roost_plugin_init and
 * roost_plugin_shutdown, and nothing else; ROOST_PLUGIN defines them:
 *
 *     #define ROOST_SDK_UNSTABLE_API
 *     #define ROOST_PLUGIN_ID "hello"
 *     #define ROOST_PLUGIN_QT_VERSION "6.8"
 *     #include <roost/plugin.h>
 *
 *     static int32_t plugin_init(const roost_host* host, void** ctx);
 *     static void plugin_shutdown(void* ctx);
 *     ROOST_PLUGIN(plugin_init, plugin_shutdown)
 *
 * ROOST_PLUGIN_QT_VERSION is "" when the library does not link Qt. Build the
 * library with hidden symbol visibility: ROOST_PLUGIN_EXPORT makes the three
 * functions visible, everything else stays private to the plugin.
 *
 * Compatibility rules:
 *  - The first four fields of roost_plugin_info (struct_size, sdk_major,
 *    sdk_minor, id), with the 4-byte hole at offset 12 between sdk_minor and
 *    id, are a frozen prefix: every roost, present and future, reads them to
 *    decide whether the plugin may load at all. Nothing is inserted before or
 *    between them, and their types and offsets never change.
 *  - roost_host and every table of functions are only appended to. A reader
 *    uses a field only when struct_size covers it: ROOST_HAS_FIELD(ptr, type,
 *    field), that is offsetof(field) + sizeof(field) <= struct_size.
 *  - An incompatible change is roost_host_v2 next to roost_host, never an edit.
 *  - Memory is released by the side that allocated it. Data that crosses the
 *    boundary is copied by the callee if it is needed after the call returns.
 *  - While the major version is 0 the API is not stable: the header refuses to
 *    compile unless ROOST_SDK_UNSTABLE_API is defined, and roost loads a plugin
 *    only when its sdk_minor equals the minor of roost.
 *
 * Threads and lifetimes:
 *  - init and shutdown run in the GUI thread, as do all callbacks. Of the
 *    functions of roost_host only post_to_gui and log may be called from any
 *    thread; the others only from the GUI thread. From another thread roost
 *    refuses them (call and subscribe return 0, publish -1, unsubscribe does
 *    nothing) and logs a warning.
 *  - shutdown is not called when init returned non-zero: init cleans up after
 *    itself. If init returns non-zero, roost closes the host before control
 *    returns to the event loop: no callback or queued function of that plugin
 *    runs (what init had made pending, a call or a post_to_gui, is cancelled).
 *  - The roost_host pointer is valid until shutdown returns. The plugin stops
 *    its own threads before it returns from shutdown.
 *  - Before shutdown roost cancels the subscriptions and the pending calls of
 *    the plugin: no callback of them runs afterwards. A post_to_gui function
 *    that is still queued when the plugin closes is dropped, never called.
 *  - Strings (method, pattern, name, message) are NUL-terminated UTF-8.
 *    Payloads, results and error data are (pointer, length) UTF-8 JSON, not
 *    NUL-terminated; a payload (NULL, 0) is empty.
 *  - Functions and callbacks never throw across the boundary; in C++ the three
 *    exported functions are noexcept, so an exception ends in std::terminate.
 */
#ifndef ROOST_PLUGIN_H
#define ROOST_PLUGIN_H

#define ROOST_SDK_VERSION_MAJOR 0
#define ROOST_SDK_VERSION_MINOR 1

#if ROOST_SDK_VERSION_MAJOR == 0 && !defined(ROOST_SDK_UNSTABLE_API)
#error "roost/plugin.h: SDK 0.x is unstable, define ROOST_SDK_UNSTABLE_API"
#endif

#if !defined(__LP64__) && !defined(_LP64)
#error "roost/plugin.h: LP64 only (64-bit pointers and size_t)"
#endif

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
#define ROOST_PLUGIN_LINKAGE extern "C"
#define ROOST_NOEXCEPT noexcept
#else
#define ROOST_PLUGIN_LINKAGE
#define ROOST_NOEXCEPT
#endif

/* Only clang and gcc can export a symbol from a library built with hidden
 * visibility; elsewhere the header can be included, but ROOST_PLUGIN cannot be
 * used. */
#if defined(__GNUC__) || defined(__clang__)
#define ROOST_PLUGIN_EXPORT __attribute__((visibility("default")))
#else
#define ROOST_PLUGIN_EXPORT
#endif

/*
 * True when the table that ptr points to is big enough to hold field: the
 * reader of a table of a newer or older SDK checks it before it uses a field.
 * ptr is a roost_host* or a roost_plugin_info*, type is the struct.
 */
#define ROOST_HAS_FIELD(ptr, type, field) \
    ((ptr)->struct_size >= offsetof(type, field) + sizeof((ptr)->field))

#ifdef __cplusplus
extern "C" {
#endif

/*
 * The encoding of every payload that crosses the boundary, declared in
 * roost_plugin_info.encoding. JSON is UTF-8, passed as (const char*, size_t)
 * and not NUL-terminated.
 */
#define ROOST_ENCODING_JSON 1u

/* Levels of roost_host.log. */
#define ROOST_LOG_DEBUG 0
#define ROOST_LOG_INFO 1
#define ROOST_LOG_WARNING 2
#define ROOST_LOG_ERROR 3

/*
 * The answer of roost_plugin_query. The frozen prefix is described at the top.
 * The pointers point to static storage of the plugin. reserved closes the
 * struct without trailing padding, so sizeof grows with every appended field;
 * it is 0.
 */
typedef struct roost_plugin_info {
    /* sizeof(roost_plugin_info) of the SDK the plugin was built with. */
    uint32_t struct_size;
    /* ROOST_SDK_VERSION_MAJOR and ROOST_SDK_VERSION_MINOR. */
    uint32_t sdk_major;
    uint32_t sdk_minor;
    /* The plugin id of the manifest, NUL-terminated UTF-8. */
    const char* id;
    /* "major.minor" of the Qt the library links, "" if none. */
    const char* qt_version;
    /* ROOST_ENCODING_*. */
    uint32_t encoding;
    /* 0. */
    uint32_t reserved;
} roost_plugin_info;

/* The error of a call. The strings live until the callback returns. */
typedef struct roost_error {
    int32_t code;
    /* NUL-terminated UTF-8. */
    const char* message;
    /* Encoded as roost_plugin_info.encoding, or NULL. */
    const char* data;
    size_t data_size;
} roost_error;

typedef struct roost_host roost_host;

/*
 * Completion of roost_host.call. On success error is NULL and result holds the
 * answer; on failure result is NULL and error is set. The pointers live until
 * the callback returns.
 */
typedef void (*roost_call_callback)(void* user, const char* result,
                                    size_t result_size,
                                    const roost_error* error);

/*
 * An event that matches a subscription. name is NUL-terminated; name and
 * payload live until the callback returns.
 */
typedef void (*roost_event_callback)(void* user, const char* name,
                                     const char* payload, size_t payload_size);

/* A function that roost_host.post_to_gui runs in the GUI thread. */
typedef void (*roost_gui_callback)(void* user);

/*
 * The functions of roost, one table per plugin: the host knows who calls from
 * the table it gets, so every function takes it first. roost copies what it
 * gets before the function returns.
 *
 * Pass back exactly the roost_host* that init got, never a copy of the table:
 * roost finds the plugin's state from that address.
 */
struct roost_host {
    /* sizeof(roost_host) of the roost that made the table. */
    uint32_t struct_size;
    /* The minor of the SDK of roost. */
    uint32_t sdk_minor;

    /*
     * Calls a method of the API catalogue (docs/design/04-protocol.md,
     * section 4); payload is its params. (NULL, 0) means no params. cb may be
     * NULL: the answer is dropped. cb runs at most once and never before call
     * returns, as the callback of Roost.call. Returns the id of the call, or
     * 0 when roost refused it: then cb never runs. A call cannot be cancelled
     * yet.
     */
    uint64_t (*call)(const roost_host* host, const char* method,
                     const char* payload, size_t payload_size,
                     roost_call_callback cb, void* user);

    /*
     * Events whose name matches pattern. Returns an id for unsubscribe, or 0
     * on failure.
     */
    uint64_t (*subscribe)(const roost_host* host, const char* pattern,
                          roost_event_callback cb, void* user);
    /* May be called from the callback of the subscription itself. */
    void (*unsubscribe)(const roost_host* host, uint64_t subscription);

    /* Returns 0 on success. */
    int32_t (*publish)(const roost_host* host, const char* name,
                       const char* payload, size_t payload_size);

    /*
     * Any thread. Runs fn(user) in the GUI thread; returns 0 when it is
     * queued. A function still queued when the plugin closes is dropped.
     */
    int32_t (*post_to_gui)(const roost_host* host, roost_gui_callback fn,
                           void* user);

    /* Any thread. level is ROOST_LOG_*. */
    void (*log)(const roost_host* host, int32_t level, const char* message,
                size_t message_size);
};

/*
 * The three functions of a plugin, as roost looks them up. query answers the
 * handshake before init. init returns 0 on success; the ctx it sets is what
 * shutdown gets.
 */
typedef const roost_plugin_info* (*roost_plugin_query_fn)(void);
typedef int32_t (*roost_plugin_init_fn)(const roost_host* host, void** ctx);
typedef void (*roost_plugin_shutdown_fn)(void* ctx);

/* Declared here so that ROOST_PLUGIN does not trip -Wmissing-prototypes. */
ROOST_PLUGIN_EXPORT const roost_plugin_info* roost_plugin_query(void)
    ROOST_NOEXCEPT;
ROOST_PLUGIN_EXPORT int32_t roost_plugin_init(const roost_host* host,
                                              void** ctx) ROOST_NOEXCEPT;
ROOST_PLUGIN_EXPORT void roost_plugin_shutdown(void* ctx) ROOST_NOEXCEPT;

#ifdef __cplusplus
} /* extern "C" */
#endif

/*
 * ROOST_PLUGIN(init, shutdown) defines the three functions roost looks for:
 * init is a roost_plugin_init_fn and shutdown a roost_plugin_shutdown_fn, and
 * the compiler checks their types at the macro. ROOST_PLUGIN_ID and
 * ROOST_PLUGIN_QT_VERSION must be string literals, defined before the macro is
 * used. Use the macro once at file scope, without a trailing semicolon. On a
 * compiler other than clang and gcc the macro is a compile error.
 */
#if defined(__GNUC__) || defined(__clang__)
#define ROOST_PLUGIN(init_fn, shutdown_fn)                                \
    ROOST_PLUGIN_LINKAGE ROOST_PLUGIN_EXPORT const roost_plugin_info*     \
    roost_plugin_query(void) ROOST_NOEXCEPT {                             \
        static const roost_plugin_info info = {sizeof(roost_plugin_info), \
                                               ROOST_SDK_VERSION_MAJOR,   \
                                               ROOST_SDK_VERSION_MINOR,   \
                                               ROOST_PLUGIN_ID,           \
                                               ROOST_PLUGIN_QT_VERSION,   \
                                               ROOST_ENCODING_JSON,       \
                                               0};                        \
        return &info;                                                     \
    }                                                                     \
    ROOST_PLUGIN_LINKAGE ROOST_PLUGIN_EXPORT int32_t roost_plugin_init(   \
        const roost_host* host, void** ctx) ROOST_NOEXCEPT {              \
        const roost_plugin_init_fn roost_checked = init_fn;               \
        return roost_checked(host, ctx);                                  \
    }                                                                     \
    ROOST_PLUGIN_LINKAGE ROOST_PLUGIN_EXPORT void roost_plugin_shutdown(  \
        void* ctx) ROOST_NOEXCEPT {                                       \
        const roost_plugin_shutdown_fn roost_checked = shutdown_fn;       \
        roost_checked(ctx);                                               \
    }
#elif defined(__cplusplus)
#define ROOST_PLUGIN(init_fn, shutdown_fn)                   \
    static_assert(false,                                     \
                  "ROOST_PLUGIN needs clang or gcc (symbol " \
                  "visibility)");
#else
#define ROOST_PLUGIN(init_fn, shutdown_fn) \
    _Static_assert(0, "ROOST_PLUGIN needs clang or gcc (symbol visibility)");
#endif

#endif /* ROOST_PLUGIN_H */
