/*
 * roost/plugin.h: the C ABI of native plugins (docs/design/05-plugins.md,
 * docs/design/adr/013-native-plugins-c-abi.md).
 *
 * C11, fixed-width integers, no Qt and no C++ types. The header is usable from
 * C++17 and newer. A plugin is a shared library that exports three functions,
 * roost_plugin_query, roost_plugin_init and roost_plugin_shutdown, and nothing
 * else; ROOST_PLUGIN defines them:
 *
 *     #define ROOST_SDK_UNSTABLE_API
 *     #define ROOST_PLUGIN_ID "hello"
 *     #define ROOST_PLUGIN_QT_VERSION "6.8"
 *     #include <roost/plugin.h>
 *
 *     static int32_t Init(const roost_host* host, void** ctx);
 *     static void Shutdown(void* ctx);
 *     ROOST_PLUGIN(Init, Shutdown)
 *
 * ROOST_PLUGIN_QT_VERSION is "" when the library does not link Qt.
 *
 * Compatibility rules:
 *  - The first four fields of roost_plugin_info (struct_size, sdk_major,
 *    sdk_minor, id) are frozen forever: every roost, present and future, reads
 *    them to decide whether the plugin may load at all. Nothing is inserted
 *    before or between them, and their types never change.
 *  - roost_host and every table of functions are only appended to. A caller
 *    checks struct_size before it uses a field that a newer SDK added.
 *  - An incompatible change is roost_host_v2 next to roost_host, never an edit.
 *  - Memory is released by the side that allocated it. Data that crosses the
 *    boundary is copied by the callee if it is needed after the call returns.
 *  - While the major version is 0 the API is not stable: the header refuses to
 *    compile unless ROOST_SDK_UNSTABLE_API is defined, and roost loads a plugin
 *    only when its sdk_minor equals the minor of roost.
 *
 * Threads: post_to_gui and log may be called from any thread; every other
 * function of roost_host only from the GUI thread. Callbacks arrive in the GUI
 * thread.
 */
#ifndef ROOST_PLUGIN_H
#define ROOST_PLUGIN_H

#include <stddef.h>
#include <stdint.h>

#define ROOST_SDK_VERSION_MAJOR 0
#define ROOST_SDK_VERSION_MINOR 1

#if ROOST_SDK_VERSION_MAJOR == 0 && !defined(ROOST_SDK_UNSTABLE_API)
#error "roost/plugin.h: SDK 0.x is unstable, define ROOST_SDK_UNSTABLE_API"
#endif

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
 * The answer of roost_plugin_query. The first four fields are frozen forever.
 * The pointers point to static storage of the plugin.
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
 * answer; on failure result is NULL and error is set.
 */
typedef void (*roost_call_callback)(void* user, const char* result,
                                    size_t result_size,
                                    const roost_error* error);

/* An event that matches a subscription. name is NUL-terminated. */
typedef void (*roost_event_callback)(void* user, const char* name,
                                     const char* payload, size_t payload_size);

/* A function that roost_host.post_to_gui runs in the GUI thread. */
typedef void (*roost_gui_callback)(void* user);

/*
 * The functions of roost, one table per plugin: the host knows who calls from
 * the table it gets, so every function takes it first. Strings are UTF-8,
 * payloads are encoded as roost_plugin_info.encoding; roost copies what it
 * gets before the function returns.
 */
struct roost_host {
    /* sizeof(roost_host) of the roost that made the table. */
    uint32_t struct_size;
    /* The minor of the SDK of roost. */
    uint32_t sdk_minor;

    /*
     * A method of the API catalogue (docs/design/04-protocol.md, section 4);
     * cb gets the answer.
     */
    void (*call)(const roost_host* host, const char* method,
                 const char* payload, size_t payload_size,
                 roost_call_callback cb, void* user);

    /*
     * Events whose name matches pattern. Returns an id for unsubscribe, or 0
     * on failure.
     */
    uint64_t (*subscribe)(const roost_host* host, const char* pattern,
                          roost_event_callback cb, void* user);
    void (*unsubscribe)(const roost_host* host, uint64_t subscription);

    /* Returns 0 on success. */
    int32_t (*publish)(const roost_host* host, const char* name,
                       const char* payload, size_t payload_size);

    /* Any thread. Runs fn(user) in the GUI thread; 0 when it is queued. */
    int32_t (*post_to_gui)(const roost_host* host, roost_gui_callback fn,
                           void* user);

    /* Any thread. level is ROOST_LOG_*. */
    void (*log)(const roost_host* host, int32_t level, const char* message,
                size_t message_size);
};

#ifdef __cplusplus
} /* extern "C" */
#endif

/*
 * ROOST_PLUGIN(init, shutdown) defines the three functions roost looks for.
 *
 *   int32_t init(const roost_host* host, void** ctx);
 *   void shutdown(void* ctx);
 *
 * init returns 0 on success; the ctx it sets is what shutdown gets.
 * ROOST_PLUGIN_ID and ROOST_PLUGIN_QT_VERSION must be string literals,
 * defined before the macro is used. Use the macro once at file scope, without
 * a trailing semicolon.
 */
#ifdef __cplusplus
#define ROOST_PLUGIN_LINKAGE extern "C"
#else
#define ROOST_PLUGIN_LINKAGE
#endif

#if defined(__GNUC__) || defined(__clang__)
#define ROOST_PLUGIN_EXPORT __attribute__((visibility("default")))
#else
#error "roost/plugin.h: only clang and gcc are supported"
#endif

#define ROOST_PLUGIN(init_fn, shutdown_fn)                               \
    ROOST_PLUGIN_LINKAGE ROOST_PLUGIN_EXPORT const roost_plugin_info*    \
    roost_plugin_query(void) {                                           \
        static const roost_plugin_info info = {                          \
            sizeof(roost_plugin_info), ROOST_SDK_VERSION_MAJOR,          \
            ROOST_SDK_VERSION_MINOR,   ROOST_PLUGIN_ID,                  \
            ROOST_PLUGIN_QT_VERSION,   ROOST_ENCODING_JSON};             \
        return &info;                                                    \
    }                                                                    \
    ROOST_PLUGIN_LINKAGE ROOST_PLUGIN_EXPORT int32_t roost_plugin_init(  \
        const roost_host* host, void** ctx) {                            \
        return init_fn(host, ctx);                                       \
    }                                                                    \
    ROOST_PLUGIN_LINKAGE ROOST_PLUGIN_EXPORT void roost_plugin_shutdown( \
        void* ctx) {                                                     \
        shutdown_fn(ctx);                                                \
    }

#endif /* ROOST_PLUGIN_H */
